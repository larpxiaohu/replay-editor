// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "../replay/look.hpp"
#include "replay/freecam/free_cam.h"
#include "replay/overlay_track.hpp"
#include "replay_editor/camera.hpp"

#include "../replay/export_preset.hpp"
#include "replay/settings.hpp"
#include <array>
#include <chrono>
#include "replay/clip_format.hpp"
#include "replay/clip_world.hpp"
#include <cstdint>
#include <optional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "replay_editor/first_run.hpp"

namespace replay::tracks { class SceneTrack; }

namespace replay_editor::ui {

// IDs are persistent service IDs. Zero denotes no selection.
using Id = std::uint64_t;
struct GalleryPreview {
    static constexpr int width=36, height=20;
    std::array<uint32_t,width*height> rgba;
};
struct MovieFrame {
    unsigned width{}, height{};
    std::vector<std::uint8_t> rgba;
    std::uint64_t serial{};
};
struct FinishedMovie {
    Id id{};
    std::string name;
    std::string date;
    std::string unplayableReason;
    double durationSeconds{};
    std::uintmax_t bytes{};
    unsigned width{}, height{}, frameCount{};
    bool isPngSequence{};
    bool playable{};
    std::shared_ptr<const GalleryPreview> preview;
};
struct Clip {
    Id id{};
    std::string name;
    double durationSeconds{};
    std::uint64_t thumbnail{}; // GPU texture ID valid through the overlay draw submission
    bool favourite{};
    std::shared_ptr<const GalleryPreview> preview;
    bool hasPicture{};
    float pictureCoveragePercent{-1.f}; // <0 unknown, 0..100 recorded picture coverage
    bool hasSceneTrack{};
};
// Numeric values are part of the CMRK disk format (film needs CMRK v3).
enum class Blend { cut=0, linear=1, smooth=2, spline=3, ease=4, dolly=5, film=6 };
enum class Camera { recorded=0, free=1, front=2, back=3, side=4, top=5, lookAt=6, attached=7 };
enum class ShakePreset : std::uint8_t {
    none = 0,
    subtle = 1,
    handheld = 2,
    walking = 3,
    running = 4,
    vehicle = 5,
    roughRoad = 6,
    airTurbulence = 7,
    drunk = 8,
    earthquake = 9,
    explosion = 10,
    gunshot = 11,
    steadicam = 12,
    custom = 13
};
inline constexpr std::size_t shakePresetCount = 14;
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
// How an attached camera turns with its subject.
enum class FollowTurn : std::uint8_t { full=0, heading=1, none=2 };
enum class HandleMode : std::uint8_t { automatic=0, aligned=1, broken=2 };
// A film key. Consecutive markers joined by Blend::film form one move: one curve
// through every key, travelled at a speed that never jumps. The three move-wide
// options count for the whole move when any of its keys sets them.
struct FilmKey {
    float slow{-1};         // <0 automatic (flow through, rest at both ends), 0 flow, 1 stop here
    bool constantSpeed{};   // move-wide: even speed along the path; inner key times give way
    bool realTime{};        // move-wide: the camera keeps its pace while the world slows down
    bool dollyZoom{};       // move-wide: the lens holds the width of the picture at the subject
    bool rampSpeed{true};   // the replay speed slides to the next key's instead of stepping
    bool keepClear{};       // stay out of walls and above the ground
    HandleMode handles{HandleMode::automatic};
    float handleIn[3]{}, handleOut[3]{}; // metres from the key, in the key's own space
    FollowTurn turn{FollowTurn::full};
    float followSmooth{};   // seconds, without delay: the recording knows what comes next
    float aimLead{}, aimLag{}; // seconds the look-at point runs ahead of or behind the subject
    float aimHeight{};      // metres above the look-at point
    TargetBinding focusOn{}; // empty: the look-at or attach target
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
    ShakePreset shakePreset{ShakePreset::handheld};
    float shakeFrequencyHz{6.f};
    std::uint32_t shakeSeed{0};
    std::optional<FilmKey> film{};
};
// World-space line of the camera's path plus the view it is looked at from.
struct CameraPath {
    struct Point {
        double seconds{};
        std::array<double,3> position{}, forward{};
        bool cut{}; // do not join this point to the one before it
    };
    std::vector<Point> points, keys;
    camera::Pose view{};
    double playheadSeconds{};
};
struct ProjectEntry {
    Id id{};
    std::string name;
};
struct Segment {
    Id id{}, clip{};
    std::string name;
    double inSeconds{}, outSeconds{};
    bool useSceneReplay{};
    bool hasSceneTrack{};
    double rawSeconds{};              // length of the recording
    double filmStart{}, filmLength{}; // where it lies in the film, slow motion counted
    int joinNext{};                   // what leads to the following clip (FilmJoin), 0: a plain cut
    double joinSeconds{};
};
// Order as in replay::film::Join.
enum class FilmJoin { cut = 0, black, white, dissolve, wipeLeft, wipeRight, wipeUp, wipeDown, iris };
inline constexpr int filmJoinCount = 9;
struct FilmMusic {
    std::string file;
    double start{}, length{}, source{}, fileSeconds{}; // seconds
    double fadeIn{}, fadeOut{};
    int gain{100};
    float bpm{}, strength{};
    int tempo{};          // 0 as found, 1 half, 2 double
    double shift{};       // seconds
    bool listening{};     // the beat is still being looked for
    std::string error;
    std::shared_ptr<const std::vector<std::uint8_t>> peaks; // 50 a second, of the whole file
};
struct FilmBeat { float seconds{}; bool bar{}; };
// The open project as one film. All times in seconds of the film.
struct Film {
    double seconds{}, length{};
    bool playing{}, waiting{}; // waiting: the next clip's people are not there yet
    std::uint32_t played{};    // counts the times it came to its end
    std::vector<FilmMusic> music;
    std::shared_ptr<const std::vector<FilmBeat>> beats;
    std::vector<double> marks;
    int startJoin{}, endJoin{};
    double startSeconds{}, endSeconds{};
    double endFade{};          // music, at the end of the film
    int gameGain{100};         // recorded sound, percent
    bool canUndo{}, canRedo{};
};
struct FileRow { std::string name, path; bool isFolder{}; };
struct FileList {
    bool open{}, atTop{};
    std::string folder, parent;
    std::vector<FileRow> rows;
};
struct SceneActor {
    Id id{}; // stable_id from ETRK v2 scene track
    std::uint64_t modelHash{};
    std::uint32_t kind{}; // 1=ped, 2=vehicle, 3=prop
    bool isPlayer{};
    double firstSeconds{};
    double lastSeconds{};
    std::uint32_t sampleCount{};
    bool aliveAtPlayhead{};
    std::optional<std::array<double, 3>> position;
    replay::freecam::Vec3 rotation{};
    std::string name;
};
// How fast the world may go on while the film of a Frozen Shot is made. 0: it stands.
inline constexpr float worldSpeeds[]{0.f, .04f, .06f, .12f, .25f};
struct FrozenShotState {
    bool active{};
    bool hasTitlePublisher{};
    bool hasPreCull{};
    bool hudHidden{};
    bool previewing{};
    bool exporting{};
    bool canSaveStill{};
    bool bannerVisible{true};
    float speedScale{1.0f};
    float baseSpeed{5.0f};
    float fov{60.0f};
    float lookSensitivity{1.0f};
    bool invertLookY{};
    float smoothing{1.0f};
    double durationSeconds{4.0};
    double previewSeconds{0.0};
    bool canSlow{};        // the host can take single steps in a frozen world
    float worldSpeed{};    // one of worldSpeeds
    std::array<float, 3> position{};
    std::array<float, 3> rotationDegrees{};
    std::size_t markerCount{};
};
struct DirectorCastModel {
    std::uint32_t kind{1}; // 1=ped, 2=vehicle
    std::uint64_t modelHash{};
    bool clonePlayer{};
    std::uint32_t defaultOutfit{};
    std::string label;
    std::string source;
    int validation{}; // 0=unverified, 1=validating, 2=valid, 3=invalid
};
struct DirectorWeatherOption {
    std::uint32_t hash{};
    std::string label;
    std::string source;
};
struct DirectorActorView {
    Id id{};
    std::string name;
    std::uint32_t kind{1};
    std::uint64_t modelHash{};
    bool clonePlayer{};
    bool visible{true};
    std::array<float, 3> position{};
    float headingDegrees{};
    float pitchDegrees{};
    float rollDegrees{};
    std::uint32_t outfitId{};
    std::uint8_t primaryColor{};
    std::uint8_t secondaryColor{};
    float dirtLevel{};
    bool hasAppearance{};
    Id parentActorId{};
    std::int32_t seatOrSlot{-3};
    std::array<float, 3> attachOffset{};  // prop in a hand
    std::array<float, 3> attachDegrees{}; // pitch, roll, heading
    bool hasPose{};
    std::string poseLabel;
    std::uint32_t poseBoneCount{};
    std::int32_t puppetStatus{}; // 0=draft/pending, 1=ready, -1=failed
    std::uint64_t puppetId{};
    std::string statusDetail;
    bool hasAnim{};
    std::string animLabel;
    std::uint32_t animDict{};
    std::uint32_t animClip{};
    bool animLoop{true};
    bool animHold{};
    float animRate{1.0f};
    std::int32_t animState{};    // XiaohuAnimState
    std::uint32_t animRefusal{}; // XiaohuAnimRefusal
    float animPhase{};
    float animLengthSeconds{};
};
struct DirectorAnimOption {
    std::string textKey; // empty: the player's own, `label` as typed
    std::string label;
    std::uint32_t dict{};
    std::uint32_t clip{};
    float lengthSeconds{};
    bool loop{true};
    bool own{};
    int availability{}; // 0 unknown, 1 being looked for, 2 in this game, 3 not
};
struct DirectorAnimClip {
    std::uint32_t clip{};
    float lengthSeconds{};
    std::string name;
};
struct DirectorState {
    bool hostSupportsStaging{};
    bool hostSupportsPose{};
    bool hostSupportsAppearance{};
    bool hostSupportsTheatre{};
    bool hostSupportsProps{};
    bool snapping{};
    bool rehearsing{};
    bool actionRecording{};
    bool freecamActive{};
    bool validatingModel{};
    std::uint64_t leaseId{};
    std::uint32_t puppetsTotal{};
    std::uint32_t puppetsReady{};
    std::uint32_t puppetsPending{};
    std::uint32_t puppetsFailed{};
    std::string sceneName{"Untitled"};
    std::vector<std::string> savedScenes;
    std::vector<DirectorCastModel> castCatalog;
    std::vector<DirectorWeatherOption> weatherCatalog;
    std::vector<DirectorActorView> actors;
    bool hostSupportsAnims{};
    bool hostListsAnims{};
    std::vector<DirectorAnimOption> animOptions;
    std::shared_ptr<const std::vector<std::uint32_t>> animGroups; // rising
    std::uint32_t animBrowseGroup{};
    bool animBrowseLoading{};
    std::uint32_t animBrowseRefusal{};
    std::shared_ptr<const std::vector<DirectorAnimClip>> animBrowseClips;
    Id selectedActor{};
    bool weatherOverride{};
    std::uint32_t weatherFrom{};
    std::uint32_t weatherTo{};
    float weatherBlend{};
    bool timeOverride{};
    int timeHour{12};
    int timeMinute{0};
    bool pauseScripts{true};
    bool suppressSpawns{true};
    bool freezeAmbient{true};
    bool hidePlayer{true};
    std::string notice;
};
struct DirectorPayload {
    std::string name;
    std::uint32_t kind{1};
    std::uint64_t modelHash{};
    bool clonePlayer{};
    bool visible{true};
    std::array<float, 3> position{};
    float headingDegrees{};
    float pitchDegrees{};
    float rollDegrees{};
    std::uint32_t outfitId{};
    std::uint8_t primaryColor{};
    std::uint8_t secondaryColor{};
    float dirtLevel{};
    bool applyAppearance{};
    Id parentActorId{};
    std::int32_t seatOrSlot{-3};
    std::array<float, 3> attachOffset{};
    std::array<float, 3> attachDegrees{};
    bool onGround{}; // set a prop down as soon as it stands in the world
    Id sourceClipActorId{};
    bool flag{};
    std::uint32_t weatherFrom{};
    std::uint32_t weatherTo{};
    float weatherBlend{};
    int timeHour{12};
    int timeMinute{0};
    bool pauseScripts{true};
    bool suppressSpawns{true};
    bool freezeAmbient{true};
    bool hidePlayer{true};
    std::uint32_t animDict{};
    std::uint32_t animClip{};
    bool animLoop{true};
    bool animHold{};
    float animRate{1.0f};
    float animLengthSeconds{};
};
struct Snapshot {
    std::vector<ProjectEntry> projects;
    std::vector<Segment> segments;
    Id activeProject{}, activeSegment{};
    std::vector<Clip> clips;
    std::vector<Marker> markers;
    Id activeClip{};
    double playheadSeconds{};
    // While a clip plays: where it was, and when. The picture works out its own moment from it.
    double playedFrom{};
    std::chrono::steady_clock::time_point playedAt{};
    float playbackPercent{100};
    double trimStartSeconds{}, trimEndSeconds{-1}; // -1 uses the full clip end
    bool playing{}, recording{}, canRecord{}, canSaveBuffer{};
    std::string status;
    std::vector<CameraTarget> cameraTargets{}; // Recorded IDs scoped to this clip.
    SplineSettings splineDefaults{};
    replay::format::AudioMix projectAudio{};
    replay::fx::Grade exportGrade{};
    replay::exporting::Preset exportPreset{};
    int exportCodec{0};
    int exportQuality{2};
    int exportMotionBlur{0};
    int exportLetterbox{0};
    int exportFilmGrain{0};
    bool exportChapters{true};
    int exportFps{60};
    int exportSpeed{1};         // time-lapse: seconds of the clip per second of film
    std::string finishedExport; // the last film, or the part that was kept
    int uiScalePercent{100};
    int recIndicator{0};
    bool canUndo{};
    bool canRedo{};
    bool showCameraPath{true};
    bool helpVisible{};
    std::vector<replay::format::Cue> cues;
    replay::format::ClipWorld clipWorld{}; // time of day and weather of this clip
    std::vector<std::uint32_t> hostWeathers; // the kinds of weather the game knows
    bool liveLook{true};        // colours, bars and grain of the film in the picture seen now
    bool depthMissing{};        // blur is asked for and the game gives no depth
    // Immutable, including unsaved per-segment tracks, for playback/export workers.
    std::shared_ptr<const replay::format::Project> projectDocument;
    std::optional<replay::freecam::TargetFrame> recordedCamera;
    std::vector<FinishedMovie> movies;
    Id activeMovie{};
    double moviePlayheadSeconds{};
    bool moviePlaying{};
    std::shared_ptr<const MovieFrame> moviePreview;
    std::uint64_t moviePreviewTexture{};
    FrozenShotState frozen{};
    bool hostHasSceneReplay{};
    bool clipHasSceneTrack{};
    bool sceneReplayActive{};
    bool sceneFreecamActive{};
    bool sceneHasTitlePublisher{true};
    std::uint32_t scenePuppetsTotal{};
    std::uint32_t scenePuppetsReady{};
    std::uint32_t scenePuppetsPending{};
    std::uint32_t scenePuppetsFailed{};
    int sceneHostPuppetCap{64};
    float sceneActiveFocusMeters{};
    float sceneActiveBlurPercent{};
    float sceneActiveShakePercent{};
    float sceneActiveSpeedPercent{100.f};
    std::vector<SceneActor> sceneActors{};
    Id selectedActor{};
    Camera sceneTargetMode{Camera::recorded};
    TargetBinding sceneTarget{};
    std::string sceneNotice;
    DirectorState director{};
    // First use: which device the player holds, how far they have come.
    bool padInUse{};
    bool guideVisible{};
    bool saving{};          // a finished recording is being written
    bool unsavedEdits{};    // the open clip or project is not on the disk as it is here
    bool exporting{};
    bool exportedOnce{};    // since this clip was opened
    bool shotPlayed{};      // the shot with its camera keys was looked at
    bool shotPreview{};     // flying is paused, the camera follows its keys
    double recordingSeconds{};
    std::string toast;      // one line for a player with the editor closed
    Film film{};
    FileList files{};
    // The 3D recording of the open clip and of the one that follows it in the film.
    std::shared_ptr<const replay::tracks::SceneTrack> sceneTrack, nextSceneTrack;
    double nextSceneSeconds{};
    std::vector<Marker> nextMarkers;
    SplineSettings nextSpline{};
    bool movieHasSound{};
    std::shared_ptr<const MovieFrame> flatPicture; // of a clip that has no 3D recording
};
// Camera keys: markers that move the camera away from the recorded view.
std::size_t cameraKeyCount(const Snapshot&) noexcept;
first_run::Step guideStep(const Snapshot&) noexcept;
enum class Action {
    splitSegment = 64, setFavourite, // source seconds for split, value 1/0 for favourite
    addCue = 96, removeCue,
    selectExportPreset = 129,
    setExportGrade = 128,
    setExportOptions = 130,
    undoEdit = 131,
    redoEdit = 132,
    renameProject = 133,
    setThumbnail = 134,
    enterSceneReplay = 140,
    exitSceneReplay,
    exportSceneClip,
    setSceneTarget,
    selectActor,
    focusActor,
    setSegmentMode,
    applySceneFreecamToMarker,
    saveStill = 160, openMovie, toggleMoviePlayback, seekMovie, closeMovie, deleteMovie,
    openExportsFolder, refreshMovies, showMovieInFolder,
    frozenAddMarker = 192, frozenRemoveMarker, frozenClearMarkers,
    frozenTogglePreview, frozenScrubPreview, frozenExportDolly,
    frozenSetDuration, frozenSetSpeedScale, frozenSetFov,
    frozenSetSensitivity, frozenSetInvertY, frozenSetSmoothing,
    frozenToggleBanner, captureStill, frozenSetWorldSpeed,
    directorNewScene = 220, directorSaveScene, directorLoadScene, directorDeleteScene,
    directorRefreshScenes, directorAddActor, directorRemoveActor, directorSelectActor,
    directorUpdateActor, directorPlaceActorAtCamera, directorCaptureActorPose,
    directorClearActorPose, directorAddCustomModel, directorValidateModel,
    directorSetWeather, directorSetTime, directorSetTheatre,
    directorRehearse, directorAction, directorCut, directorTeardown,
    directorSnapProp, directorPickProp,
    directorPlayAnim = 270, directorStopAnim, directorBrowseAnims, directorKeepAnim,
    directorForgetAnim,
    flyCamera = 300,  // enter the clip if need be, free the camera, hide the window
    sceneSetKey,      // camera key at the playhead from where the player flies
    sceneJump,        // value: seconds, stays inside the clip
    scenePlayShot,    // play along the camera keys and come back to flying
    toggleGuide, saveEdits,
    toggleRecording = 0, saveBuffer, openClip, togglePlayback, seek, playbackSpeed,
    addMarker, moveMarker, changeMarker, removeMarker, saveClip, exportClip, closeEditor,
    setTrimStart, setTrimEnd, archiveClip,
    openProject, newProject, appendSegment, openSegment, moveSegment, removeSegment,
    duplicateSegment, saveProject, exportProject,
    toggleEditor, toggleHelp, toggleFreecam, stepFrame, stepSpeed, hideUi, stop, setProjectAudio,
    setMarkers = 350, // Command::markers replaces the whole camera path in one undo step (id 0: new)
    toggleCameraPath,
    setClipWorld = 360, // Command::world
    setLiveLook,        // value 1 or 0
    // The film (project page). Values are seconds of the film unless said otherwise.
    playFilm = 400,   // value: from where, below 0 from the playhead
    stopFilm,
    holdFilm,         // value 1: wait, 0: go on
    seekFilm,
    setJoin,          // segment: what leads to the next clip. 0 with marker 0/1: start / end of the film.
                      // choice: FilmJoin, value: its length
    setSegmentRange,  // value, value2: seconds of the clip
    setFilmLength,    // segment lasts value seconds; choice 1: its beginning moves, not its end
    placeSegment,     // choice: new place
    splitFilm, cutsOnBeats, // cutsOnBeats: choice 1 only on bars
    addMusic,         // text: file, value: where it begins
    changeMusic,      // choice: which; music: the new values
    removeMusic, addMark, removeMark,
    setFilmSound,     // value: percent of the recorded sound, value2: fade of the music at the end
    browseSounds, closeBrowser, undoFilm, redoFilm, deleteProject,
    showPictures      // value 1: hand over the recorded picture at the playhead (Snapshot::flatPicture)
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
    Id actor{};
    std::string text{};
    int exportCodec{-1};
    int exportQuality{-1};
    int exportMotionBlur{-1};
    int exportLetterbox{-1};
    int exportFilmGrain{-1};
    int exportChapters{-1};
    int exportSpeed{-1};
    DirectorPayload director{};
    std::vector<Marker> markers{}; // setMarkers
    double value2{};
    int choice{};
    FilmMusic music{};
    replay::format::ClipWorld world{}; // setClipWorld
};
class Services {
public:
    virtual ~Services() = default;
    virtual replay::settings::Values* settingsDraft() { return nullptr; }
    virtual void saveSettings() {}
    // The draft differs from what is in use.
    virtual bool settingsChanged() { return false; }
    // The next key the player presses, for the key settings. 0: none yet,
    // else 0x10000 | modifiers << 8 | virtual key.
    virtual void beginKeyCapture() {}
    virtual void cancelKeyCapture() {}
    virtual unsigned capturedKey() { return 0; }
    virtual bool keyCaptureActive() { return true; }
    // Queue or copy the command. Never mutate the current frame's snapshot.
    virtual void submit(const Command& command) = 0;
    virtual std::optional<DollyPreview> dollyPreview() { return {}; }
    // The line to draw over the picture. Null while the view is the path's own camera.
    virtual const CameraPath* cameraPath() { return nullptr; }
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
    void drawCaptureHud(bool recording, bool bufferSaved, Services& services, bool stillSaved = false,
                        double recordingSeconds = 0.);
    // What to do now, at the bottom of the screen. While flying also the controls.
    void drawNowLine(const Snapshot& snapshot, Services& services, bool editorOpen);
    void drawToast(const std::string& text);
    // `open`: the player asked for the window. Its buttons then take the pointer and the pad.
    void drawFrozenShotHud(const Snapshot& snapshot, Services& services, bool open = false);
    // Asks before a film that is being written is thrown away. True: stop it.
    static bool stopExport(Services& services, bool exporting, bool pressed);
    void drawHelpOverlay(const Snapshot& snapshot, Services& services, bool& open);
    void draw(const Snapshot& snapshot, Services& services);
    // Test runs: goes to a page by its name, for a picture of it. The clip's own
    // page (edit) shows while a clip is open.
    bool show(std::string_view page) {
        constexpr std::string_view names[] = {"home", "gallery", "edit", "projects", "movies", "director", "settings"};
        for (std::size_t i = 0; i < std::size(names); ++i)
            if (names[i] == page) { page_ = static_cast<Page>(i); return true; }
        return false;
    }
    void drawCameraPath(Services& services); // over the picture, while the free camera flies
    bool onFilmPage() const noexcept { return page_ == Page::projects; }
    // An actor is put before the camera as the Director's page says.
    void placeAsSet(Command& place) const {
        place.value = directorPlaceDistance_;
        place.director.flag = directorFaceCamera_;
        place.director.onGround = directorPropOnGround_;
    }
private:
    enum class Page { home, gallery, edit, projects, movies, director, settings };
    Page page_{Page::home}, drawnPage_{Page::home};
    bool widgetOwnedCancel_{};
    Id selectedMarker_{}, observedClip_{}, draggingMarker_{};
    SelectionIndex activeClipIndex_, selectedMarkerIndex_;
    double dragSeconds_{};
    Id archiveCandidate_{}, selectedSegment_{}, observedProject_{}, observedSegment_{}, pendingEditSegment_{};
    Id selectedMovie_{}, deleteMovieCandidate_{};
    Id selectedActorBone_{}, observedBoneActor_{};
    std::optional<Marker> markerClipboard_{};
    char renameBuf_[128]{};
    char movieFilter_[128]{};
    int movieSort_{};
    replay::format::AudioMix audioDraft_;
    std::string audioError_;
    char titleText_[256]{};
    int cueKind_{};
    float cueLength_{1};
    replay::format::CueStyle cueStyle_{};
    char musicFile_[4097]{};
    char ambienceFile_[4097]{};
    char effectFile_[4097]{};
    void audioPanel(const Snapshot&, Services&);
    void exportOptionsPanel(const Snapshot&, Services&);
    char clipFilter_[128]{};
    int gallerySort_{};
    char directorSceneName_[65]{};
    std::string observedDirectorSceneName_;
    int directorSelectedSaved_{};
    int directorSelectedCast_{};
    int directorCustomKind_{0}; // 0=ped, 1=vehicle
    char directorCustomModel_[32]{};
    char directorCustomLabel_[64]{};
    char directorActorName_[64]{};
    Id observedDirectorActor_{};
    char directorCustomWeather_[16]{};
    float directorPlaceDistance_{3.5f};
    bool directorFaceCamera_{true};
    int directorPoseClipActor_{0};
    int capturingBinding_{-1};
    std::string bindingNote_;
    std::string titleOf_, title_, hint_;
    const char* hintFrom_{};
    bool hintPad_{}, hintBuffer_{};
    replay::input::Bindings hintKeys_{};
    const char* keyHint(const Snapshot&, Services&);
    float placedWidth_{}, placedHeight_{}, helpWidth_{}, helpHeight_{}, width_{}, wantedHeight_{};
    // The layout for wide pictures (wide_layout.hpp): a bar at the top, the time line along the
    // lower edge, the settings of what is chosen at the right, the game free in the middle.
    bool wideFits(Services&);
    void drawWide(const Snapshot&, Services&, const Clip*);
    void leave(const Snapshot&, Services&);
    Page turnPage(const Snapshot&, Services&, bool& open);
    void pageBody(const Snapshot&, Services&, const Clip*, bool focusPage, Page previous, bool& open);
    int barFrame_{};   // the last frame that had the bar
    float barBottom_{}, hudRight_{}, nowTop_{}, lineHeight_{};
    bool wasWide_{}, frozenOpen_{};
    std::string statusSeen_;
    double statusAt_{-10};
    unsigned leftFrom_{}; // the pad's or arrow keys' press to the left, until it is known where it led
    void guide(const Snapshot&, Services&);
    void settingsPage(const Snapshot&, Services&);
    bool directorAnimAsked_{};
    Id directorAnimActor_{};
    char directorAnimSearch_[128]{};
    char directorAnimLabel_[64]{};
    int directorAnimGroup_{1};
    bool directorAnimLoop_{true};
    bool directorAnimHold_{};
    float directorAnimRate_{1.0f};
    std::uint32_t directorAnimLastDict_{};
    std::uint32_t directorAnimLastClip_{};
    float directorAnimLastLength_{};
    void directorAnimPanel(const DirectorActorView&, const DirectorState&, Services&);
    void directorPanel(const Snapshot&, Services&);
    float moveSeconds_{4.f}, moveDistance_{}, moveHeight_{};
    void cameraMoves(const Clip&, const Snapshot&, Services&);
    bool filmInspector(Marker&, const Clip&, const Snapshot&, Services&);
    int directorSelectedProp_{0};
    char directorPropFilter_[48]{};
    bool directorPropOnGround_{true};
    void directorPropShelf(const Snapshot&, Services&);
    bool directorPropInspector(const Snapshot&, Services&, DirectorActorView&);
    void projects(const Snapshot&, Services&, int part = 0);
    void addClip(const Snapshot&, Services&);
    void filmTools(const Snapshot&, Services&);
    void filmNeeds3d(const Snapshot&, Services&);
    // The project page (project_page.cpp).
    void filmTransport(const Snapshot&, Services&);
    void filmLine(const Snapshot&, Services&, bool wide = false);
    void filmClip(const Snapshot&, Services&, bool wide = false);
    void filmMusic(const Snapshot&, Services&, bool wide = false);
    void soundBrowser(const Snapshot&, Services&);
    double snapped(const Snapshot&, double seconds, double reach, double start, double end, Id self, bool* hit);
    float filmZoom_{1.f};
    double filmScroll_{};
    bool filmSnap_{true}, filmFollow_{true};
    enum class Grab { none, playhead, edge, front, body, music, musicEnd } grab_{Grab::none};
    Id grabbed_{};
    std::size_t grabbedMusic_{};
    double grabAt_{}, grabTime_{};
    double grabTimeAt_{};
    int selectedMusic_{-1}, musicDraftFor_{-1}, titlePlace_{};
    FilmMusic musicDraft_{};
    bool musicHeld_{}, soundHeld_{}, rangeHeld_{};
    bool musicChosen_{};                 // the song was picked last, not the clip
    bool linePulled_{};                  // the slider under the film's line
    double linePull_{}, lineSent_{};
    bool revealMovie_{};                 // bring what belongs to the film just chosen into view
    float soundDraft_[2]{100, 2}, range_[2]{}, joinDraft_{.8f};
    Id joinDraftFor_{}, rangeFor_{};
    std::string musicFolder_;
    void gallery(const Snapshot&, Services&);
    void movies(const Snapshot&, Services&);
    void timeline(const Clip&, const Snapshot&, Services&, int part = 0);
};
}
