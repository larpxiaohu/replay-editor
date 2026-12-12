// SPDX-License-Identifier: GPL-3.0-only
#include "editing.hpp"
#include "recorded_targets.hpp"
#include "replay/gallery.hpp"
#include "replay/projects.hpp"
#include "replay/marker_format.hpp"
#include "replay_editor/markers.hpp"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <map>
#include <thread>

namespace replay::controller {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using A = ui::Action;
namespace {
constexpr auto trim_tag = format::fourcc('T','R','I','M');
void require(bool ok, const std::string& reason) {
    if (!ok) throw std::runtime_error(reason);
}
uint32_t read32(const uint8_t* b) {
    return uint32_t(b[0]) | uint32_t(b[1])<<8 | uint32_t(b[2])<<16 | uint32_t(b[3])<<24;
}
// Read only the fixed size v1 header for gallery previews. Opening validates the entire file.
uint32_t duration(const fs::path& path) {
    std::ifstream input(path,std::ios::binary);
    uint8_t bytes[14];
    if (!input.read(reinterpret_cast<char*>(bytes),sizeof(bytes)) ||
        read32(bytes)!=format::fourcc('V','C','L','P') || bytes[4]!=1 || bytes[5] || read32(bytes+10)) return 0;
    return read32(bytes+6);
}
std::pair<uint64_t,uint64_t> clip_range(const format::Clip& clip) {
    for (const auto& t:clip.tracks) if (t.tag==trim_tag) {
        require(t.version==1 && t.payload.size()==8,"Unsupported clip trim track.");
        auto first=read32(t.payload.data()),last=read32(t.payload.data()+4);
        require(first<last && last<=clip.duration_ms,"Invalid clip trim.");
        return {first,last};
    }
    return {0,clip.duration_ms};
}
class Library {
    fs::path root;
    std::map<fs::path,ui::Id> paths;
    struct Preview {
        fs::file_time_type modified;
        std::shared_ptr<ui::GalleryPreview> image;
    };
    std::map<ui::Id,Preview> previews;
    ui::Id serial{};
    format::Project project;
    std::vector<ui::Id> segmentIds;
    format::Clip source;
    RecordedTargets targets;
    std::string error;

    ui::Id id(const fs::path& path) {
        auto& value = paths[path];
        if (!value) value = ++serial;
        return value;
    }
    fs::path file(ui::Id key, gallery::Kind kind) const {
        for (auto& p : paths)
            if (p.second == key && p.first.parent_path() == root/(kind == gallery::Kind::clip ? "clips" : "projects"))
                return p.first;
        throw std::runtime_error("File selection expired.");
    }
    size_t index(ui::Id key) const {
        auto i = std::find(segmentIds.begin(),segmentIds.end(),key);
        require(i!=segmentIds.end(),"Segment selection expired.");
        return size_t(i-segmentIds.begin());
    }
    void updateSegments() {
        s.segments.clear();
        for (size_t i=0; i<project.clips.size(); ++i) {
            const auto& e=project.clips[i];
            s.segments.push_back({segmentIds[i],id(root/"clips"/fs::u8path(e.file)),e.file,e.in_ms*.001,e.out_ms*.001});
        }
        s.projectAudio=project.audio;
        publishProject();
    }
    void publishProject() {
        s.projectDocument=s.activeProject ? std::make_shared<const format::Project>(project) : nullptr;
    }
    void closeClip() {
        s.activeSegment=s.activeClip=0;
        s.playing=false;
        s.markers.clear();
        s.cues.clear();
        s.cameraTargets.clear();
        s.recordedCamera.reset();
        targets={};
        source={};
    }
    void openClip(ui::Id key, ui::Id segment) {
        format::Clip opened;
        require(format::load(file(key,gallery::Kind::clip),opened,error),error);
        format::ProjectClip base;
        // Only the marker track is needed to resolve project inheritance.
        for (const auto& t : opened.tracks) if (t.tag==format::marker_tag) base.edits.push_back(t);
        std::optional<format::MarkerPath> markers;
        double first=0, last=opened.duration_ms*.001;
        if (segment) {
            const auto& entry=project.clips[index(segment)];
            require(format::read_marker_path(entry,markers,error),error);
            first=entry.in_ms*.001;
            last=entry.out_ms*.001;
        } else {
            const auto range=clip_range(opened);
            first=range.first*.001;
            last=range.second*.001;
        }
        if (!markers) require(format::read_marker_path(base,markers,error),error);
        std::vector<format::Cue> cues;
        if (!segment || !format::read_cues(project.clips[index(segment)].edits,cues))
            format::read_cues(opened.tracks,cues);
        s.cues=std::move(cues);
        if (!segment) { s.activeProject=0; project={}; segmentIds.clear(); updateSegments(); }
        source=std::move(opened);
        targets.index(source);
        s.cameraTargets.clear();
        s.recordedCamera.reset();
        s.activeClip=key;
        s.activeSegment=segment;
        s.trimStartSeconds=s.playheadSeconds=first;
        s.trimEndSeconds=last;
        s.playing=false;
        s.splineDefaults=markers ? markers->defaults : ui::SplineSettings{};
        s.markers=markers ? std::move(markers->markers) : std::vector<ui::Marker>{};
    }
    void saveClip() {
        if (s.activeSegment) {
            require(format::save(file(s.activeProject,gallery::Kind::project),project,error),error);
            return;
        }
        // Move tracks into the codec adapter to avoid copying recorded media.
        format::ProjectClip adapter;
        adapter.edits.swap(source.tracks);
        bool ok=false;
        try { ok=format::write_marker_path(adapter,{s.splineDefaults,s.markers},error); }
        catch (...) { source.tracks.swap(adapter.edits); throw; }
        source.tracks.swap(adapter.edits);
        require(ok,error);
        format::Track trim{trim_tag,1,{}};
        for (double seconds : {s.trimStartSeconds,s.trimEndSeconds}) {
            const auto value=uint32_t(std::llround(seconds*1000));
            for (unsigned i=0;i<4;++i) trim.payload.push_back(uint8_t(value>>(8*i)));
        }
        auto it=std::find_if(source.tracks.begin(),source.tracks.end(),[](auto& t){return t.tag==trim_tag;});
        if (it!=source.tracks.end()) *it=std::move(trim);
        else if (s.trimStartSeconds!=0 || std::llround(s.trimEndSeconds*1000)!=source.duration_ms)
            source.tracks.push_back(std::move(trim));
        require(format::save(file(s.activeClip,gallery::Kind::clip),source,error),error);
    }
    void marker(const ui::Command& c) {
        auto markers=s.markers;
        auto it=std::find_if(markers.begin(),markers.end(),[&](auto& m){return m.id==c.marker;});
        if (c.action==A::addMarker) {
            auto m=c.settings;
            m.id=1;
            while (std::any_of(markers.begin(),markers.end(),[&](auto& other){return other.id==m.id;})) ++m.id;
            m.seconds=c.value;
            markers.push_back(m);
        } else {
            require(it!=markers.end(),"Marker selection expired.");
            if (c.action==A::changeMarker) {
                auto m=c.settings;
                m.id=it->id; m.seconds=it->seconds; m.boundary=it->boundary;
                *it=m;
            } else {
                require(!it->boundary,"Boundary marker is fixed.");
                if (c.action==A::removeMarker) markers.erase(it);
                else it->seconds=c.value;
            }
        }
        for (auto& m : markers) require(m.seconds>=0 && m.seconds<=source.duration_ms*.001,"Marker outside clip.");
        std::stable_sort(markers.begin(),markers.end(),[](auto& a,auto& b){return a.seconds<b.seconds;});
        format::ProjectClip scratch;
        auto& destination=s.activeSegment ? project.clips[index(s.activeSegment)] : scratch;
        require(format::write_marker_path(destination,{s.splineDefaults,markers},error),error);
        s.markers.swap(markers);
        if (s.activeSegment) publishProject();
    }
public:
    ui::Snapshot s;
    explicit Library(fs::path dir): root(std::move(dir)) {}
    void advance(double elapsed) {
        while (elapsed>0 && s.playing) {
            auto next=std::upper_bound(s.markers.begin(),s.markers.end(),s.playheadSeconds,
                [](double t,const ui::Marker& m){return t<m.seconds;});
            double markerRate=next==s.markers.begin() ? 100. : std::clamp(double(std::prev(next)->speedPercent),5.,200.);
            double rate=s.playbackPercent*.0001*markerRate;
            double end=next==s.markers.end() ? s.trimEndSeconds : std::min(s.trimEndSeconds,next->seconds);
            double interval=(end-s.playheadSeconds)/rate;
            if (elapsed<interval) {s.playheadSeconds+=elapsed*rate;return;}
            elapsed-=interval;
            s.playheadSeconds=end;
            if (end<s.trimEndSeconds) continue;
            size_t following=s.activeSegment ? index(s.activeSegment)+1 : segmentIds.size();
            s.playing=false;
            if (following<segmentIds.size()) {
                openClip(s.segments[following].clip,segmentIds[following]);
                s.playing=true;
            }
        }
    }
    std::optional<freecam::camera::Pose> camera() {
        if (!s.activeClip) return {};
        targets.sample(source,s.playheadSeconds,s);
        if (s.markers.empty()) return targets.camera();
        auto m=replay_editor::markers::evaluate(s.markers,s.playheadSeconds,targets.scene(),s.splineDefaults);
        return m ? std::optional<freecam::camera::Pose>(m->camera) : std::nullopt;
    }
    void scan() {
        std::vector<gallery::Entry> clips,projects;
        require(gallery::list(root/"clips",gallery::Kind::clip,clips,error),error);
        require(gallery::list(root/"projects",gallery::Kind::project,projects,error),error);
        s.clips.clear(); s.projects.clear();
        std::map<ui::Id,Preview> current;
        for (const auto& e : clips) {
            auto key=id(e.file);
            ui::Clip clip{key,e.file.filename().u8string(),duration(e.file)*.001,0,e.favourite};
            if (e.has_thumbnail) {
                auto path=e.file;
                std::error_code ec;
                auto modified=fs::last_write_time(path.replace_extension(".bmp"),ec);
                auto prev=previews.find(key);
                if (!ec && prev!=previews.end() && prev->second.modified==modified)
                    current.emplace(key,prev->second);
                else if (!ec) {
                    std::vector<uint8_t> rgba;
                    std::string ignored;
                    Preview preview{modified,{}};
                    if (gallery::read_thumbnail(e.file,rgba,ignored)) {
                        preview.image=std::make_shared<ui::GalleryPreview>();
                        auto& image=*preview.image;
                        for (int y=0;y<image.height;++y) for (int x=0;x<image.width;++x) {
                            auto srcX=(2*x+1)*gallery::thumb_width/(2*image.width);
                            auto srcY=(2*y+1)*gallery::thumb_height/(2*image.height);
                            image.rgba[y*image.width+x]=read32(rgba.data()+4*(srcY*gallery::thumb_width+srcX));
                        }
                    }
                    current.emplace(key,std::move(preview));
                }
                auto found=current.find(key);
                if (found!=current.end()) clip.preview=found->second.image;
            }
            s.clips.push_back(std::move(clip));
        }
        previews.swap(current);
        for (const auto& e : projects) s.projects.push_back({id(e.file),e.file.stem().u8string()});
    }
    void apply(const ui::Command& c) {
        require(std::isfinite(c.value),"Invalid edit value.");
        if (c.project && c.action!=A::openProject) require(c.project==s.activeProject,"Project selection changed.");
        switch(c.action) {
        case A::newProject: case A::openProject: {
            format::Project opened;
            ui::Id key=c.project;
            if (c.action==A::newProject) {
                auto dir=root/"projects";
                fs::create_directories(dir);
                fs::path path;
                for (unsigned n=1;;++n) {
                    opened.name="Project "+std::to_string(n);
                    path=dir/(opened.name+format::project_extension);
                    if (fs::exists(path)) continue;
                    if (format::create_project(path,opened,error)) break;
                    require(fs::exists(path),error);
                }
                key=id(path);
                scan();
            } else require(format::load(file(key,gallery::Kind::project),opened,error),error);
            closeClip();
            project=std::move(opened);
            segmentIds.clear();
            for (size_t i=0;i<project.clips.size();++i) segmentIds.push_back(++serial);
            s.activeProject=key; updateSegments(); break;
        }
        case A::openClip: openClip(c.clip,0); break;
        case A::setFavourite:
            require(gallery::set_favourite(file(c.clip,gallery::Kind::clip),c.value!=0,error),error); scan(); break;
        case A::archiveClip: {
            fs::path trash;
            require(gallery::archive(file(c.clip,gallery::Kind::clip),trash,error),error);
            if (s.activeClip==c.clip) closeClip();
            scan(); break;
        }
        case A::saveProject:
            require(format::save(file(c.project,gallery::Kind::project),project,error),error); break;
        case A::setProjectAudio:
            require(s.activeProject!=0,"Select a project.");
            format::validate_audio_mix(c.projectAudio);
            project.audio=s.projectAudio=c.projectAudio;
            publishProject(); break;
        case A::appendSegment: {
            require(s.activeProject!=0,"Select a project.");
            auto path=file(c.clip,gallery::Kind::clip);
            format::Clip loaded;
            require(format::load(path,loaded,error),error);
            const auto range=clip_range(loaded);
            require(projects::insert(project,segmentIds.size(),path.filename(),range.second-range.first,error),error);
            auto& added=project.clips.back();
            added.raw_duration_ms=loaded.duration_ms;
            added.in_ms=range.first;
            added.out_ms=range.second;
            segmentIds.push_back(++serial); updateSegments(); break;
        }
        case A::openSegment: case A::moveSegment: case A::duplicateSegment: case A::splitSegment: case A::removeSegment: {
            auto i=index(c.segment);
            if (c.action==A::openSegment) openClip(s.segments[i].clip,c.segment);
            else if (c.action==A::moveSegment) {
                require(c.value==1 || c.value==-1,"Invalid segment move.");
                size_t to=c.value>0 ? i+1 : i-1;
                require(projects::move(project,i,to,error),error);
                std::swap(segmentIds[i],segmentIds[to]);
            } else if (c.action==A::removeSegment) {
                require(projects::erase(project,i,error),error);
                segmentIds.erase(segmentIds.begin()+i);
                if (s.activeSegment==c.segment) closeClip();
            } else {
                if (c.action==A::duplicateSegment) require(projects::duplicate(project,i,error),error);
                else {
                    require(c.value>=0 && c.value<=project.clips[i].raw_duration_ms*.001,"Split outside clip.");
                    require(projects::split(project,i,uint64_t(std::llround(c.value*1000)),error),error);
                    if (s.activeSegment==c.segment) s.trimEndSeconds=project.clips[i].out_ms*.001;
                }
                segmentIds.insert(segmentIds.begin()+i+1,++serial);
            }
            updateSegments(); break;
        }
        default:
            require(s.activeClip && (!c.clip || c.clip==s.activeClip) && (!c.segment || c.segment==s.activeSegment),
                    "Select the clip again.");
            switch (c.action) {
            case A::seek: s.playheadSeconds=c.value; break;
            case A::stepFrame: s.playing=false; s.playheadSeconds=targets.step(s.playheadSeconds,c.value>0); break;
            case A::stop: s.playing=false; s.playheadSeconds=s.trimStartSeconds; break;
            case A::togglePlayback:
                if (!s.playing && s.playheadSeconds>=s.trimEndSeconds) s.playheadSeconds=s.trimStartSeconds;
                s.playing=!s.playing; break;
            case A::stepSpeed: case A::playbackSpeed:
                s.playbackPercent=float(std::clamp(c.action==A::stepSpeed ? s.playbackPercent+c.value*5 : c.value,5.,200.)); break;
            case A::addMarker: case A::changeMarker: case A::moveMarker: case A::removeMarker: marker(c); break;
            case A::addCue: case A::removeCue: {
                auto next=s.cues;
                if (c.action==A::addCue) {
                    require(c.cue.end_ms<=source.duration_ms,"Overlay outside clip.");
                    require(c.cue.kind!=format::CueKind::dissolve ||
                        (s.activeSegment && index(s.activeSegment)+1<segmentIds.size()),"Dissolve requires a following segment.");
                    next.push_back(c.cue);
                } else {
                    require(c.value>=0 && c.value<next.size(),"Overlay selection changed.");
                    auto i=size_t(c.value);
                    const auto& old=next[i];
                    require(old.kind==c.cue.kind && old.begin_ms==c.cue.begin_ms && old.end_ms==c.cue.end_ms &&
                            old.text==c.cue.text,"Overlay selection changed.");
                    next.erase(next.begin()+i);
                }
                auto& tracks=s.activeSegment ? project.clips[index(s.activeSegment)].edits : source.tracks;
                format::store_cues(tracks,next);
                s.cues.swap(next);
                if (s.activeSegment) publishProject();
                break;
            }
            case A::saveClip: saveClip(); break;
            case A::setTrimStart: case A::setTrimEnd: {
                double first=c.action==A::setTrimStart ? c.value : s.trimStartSeconds;
                double last=c.action==A::setTrimEnd ? c.value : s.trimEndSeconds;
                require(first>=0 && last<=source.duration_ms*.001 && std::llround(last*1000)>std::llround(first*1000),"Invalid trim.");
                if (s.activeSegment) {
                    require(projects::trim(project,index(s.activeSegment),std::llround(first*1000),std::llround(last*1000),error),error);
                    updateSegments();
                }
                s.trimStartSeconds=first; s.trimEndSeconds=last; break;
            }
            default: throw std::runtime_error("Unknown editing command.");
            }
        }
        if (s.activeClip) s.playheadSeconds=std::clamp(s.playheadSeconds,s.trimStartSeconds,s.trimEndSeconds);
    }
};
}

struct EditingService::Worker {
    std::mutex mutex;
    std::condition_variable signal;
    bool stopping{};
    uint64_t queued{}, publishedEdits{};
    std::vector<ui::Command> pending;
    std::optional<ui::Snapshot> published;
    std::optional<freecam::camera::Pose> pose;
    Library library;
    std::thread thread;
    explicit Worker(fs::path root):library(std::move(root)),thread([this]{run();}) {}
    ~Worker() {
        { std::lock_guard lock(mutex); stopping=true; }
        signal.notify_one();
        thread.join();
    }
    void run() {
        using Clock=std::chrono::steady_clock;
        auto last=Clock::now(), refresh=last;
        auto& s=library.s;
        for (;;) {
            std::vector<ui::Command> work;
            {
                std::unique_lock lock(mutex);
                signal.wait_until(lock,s.playing ? std::min(refresh,last+16ms) : refresh,[&]{return stopping || !pending.empty();});
                if (stopping && pending.empty()) return;
                work.swap(pending);
            }
            auto now=Clock::now();
            try { library.advance(std::chrono::duration<double>(now-last).count()); }
            catch (const std::exception& e) { s.playing=false; s.status=e.what(); }
            last=now;
            if (now>=refresh) {
                try { library.scan(); } catch(const std::exception& e) { s.status=e.what(); }
                refresh=now+2s;
            }
            for (const auto& command : work) {
                try { library.apply(command); }
                catch(const std::exception& e) { s.status=e.what(); }
            }
            auto camera=library.camera();
            auto copy=s;
            std::lock_guard lock(mutex);
            if (copy.status.empty() && published) copy.status=std::move(published->status);
            publishedEdits += work.size();
            published=std::move(copy);
            pose=camera;
            s.status.clear();
        }
    }
};
fs::path default_edit_root() {
    wchar_t location[32768];
    auto count=GetEnvironmentVariableW(L"LOCALAPPDATA",location,_countof(location));
    return count && count<_countof(location) ? fs::path(location)/"ReplayEditor" : fs::path{};
}
EditingService::EditingService(fs::path root):worker_(std::make_unique<Worker>(std::move(root))) {}
EditingService::~EditingService()=default;
void EditingService::edit(const ui::Command& command, ui::Snapshot& s) {
    std::lock_guard lock(worker_->mutex);
    if (worker_->pending.size()>=512) { s.status="Editing queue full."; return; }
    worker_->pending.push_back(command);
    ++worker_->queued;
    worker_->signal.notify_one();
}
bool EditingService::snapshot(ui::Snapshot& s) {
    bool current;
    std::optional<ui::Snapshot> update;
    {
        std::lock_guard lock(worker_->mutex);
        update.swap(worker_->published);
        current = worker_->publishedEdits == worker_->queued;
    }
    if (!update) return current;
    auto& m=*update;
    s.projects=std::move(m.projects);
    s.segments=std::move(m.segments);
    s.clips=std::move(m.clips);
    s.markers=std::move(m.markers);
    s.cameraTargets=std::move(m.cameraTargets);
    s.recordedCamera=m.recordedCamera;
    s.cues=std::move(m.cues);
    s.projectAudio=std::move(m.projectAudio);
    s.projectDocument=std::move(m.projectDocument);
    s.splineDefaults=m.splineDefaults;
    s.activeProject=m.activeProject;
    s.activeSegment=m.activeSegment;
    s.activeClip=m.activeClip;
    s.playheadSeconds=m.playheadSeconds;
    s.playbackPercent=m.playbackPercent;
    s.trimStartSeconds=m.trimStartSeconds;
    s.trimEndSeconds=m.trimEndSeconds;
    s.playing=m.playing;
    if (!m.status.empty()) s.status=std::move(m.status);
    return current;
}
std::optional<freecam::camera::Pose> EditingService::view_pose() {
    std::unique_lock lock(worker_->mutex,std::try_to_lock);
    return lock ? worker_->pose : std::nullopt;
}
}
