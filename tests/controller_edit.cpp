// SPDX-License-Identifier: GPL-3.0-only
#include "controller/editing.hpp"
#include "overlay/cue_composition.hpp"
#include "replay/marker_format.hpp"
#include "replay/entity_tracks.hpp"
#include "replay/gallery.hpp"
#include <algorithm>
#include <cassert>

using namespace replay;
using namespace replay::controller;
namespace fs=std::filesystem;
namespace ui=replay_editor::ui;
using A=ui::Action;
XiaohuPresentCallback present;
struct Observed : Modules {

    ui::Snapshot latest;
    std::optional<ui::Snapshot> requestedExport;
    bool needs_submission() const override { return true; }
    std::optional<ExportPlan> export_plan(const ui::Command&, ui::Snapshot& s) override {
        requestedExport = s;
        return {};
    }
    void snapshot(ui::Snapshot& s) override { latest=s; }
};
int main() {
    const auto root=fs::temp_directory_path()/("edit-host-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    fs::create_directories(root/"clips");
    std::string error;
    const auto path=root/"clips"/"race.vclip";
    tracks::Frame frame;
    frame.generation=17;
    tracks::Prop prop{};
    prop.handle=3;
    prop.transform.axes={{{1,0,0},{0,1,0},{0,0,1}}};
    prop.transform.position={9,14,2};
    frame.props=std::vector<tracks::Prop>{prop};
    frame.camera=replay_editor::camera::Pose{{1,0,0},{0,0,1},{0,-1,0},{2,4,6},65};
    format::Track snapshots{format::fourcc('S','N','A','P'),1,{}};
    auto append=[&](uint64_t us) {
        uint8_t bytes[512];
        size_t count=0;
        assert(tracks::encode(frame,bytes,sizeof(bytes),count));
        for (unsigned i=0;i<8;++i) snapshots.payload.push_back(uint8_t(us>>(8*i)));
        for (unsigned i=0;i<4;++i) snapshots.payload.push_back(uint8_t(count>>(8*i)));
        snapshots.payload.insert(snapshots.payload.end(),bytes,bytes+count);
    };
    append(0);
    frame.generation=18;
    append(750000);
    assert(format::save(path,format::Clip{5000,{{123,1,{5,6,7}},snapshots}},error));
    uint8_t pixel[]={8,100,250,255};
    assert(gallery::write_thumbnail(path,pixel,sizeof(pixel),1,1,4,false,error));
    {
        auto service=std::make_unique<Observed>();
        auto* library=service.get();
        auto& s=library->latest;
        Controller c(std::move(service),[]()->uint64_t{return 1;},root);
        XiaohuModApi api{};
        api.size=sizeof(api); api.version=1;
        api.on_present=[](XiaohuPresentCallback f){present=f;return 1;};
        api.on_input=[](XiaohuInputCallback){return 1;};
        api.on_submitted=[](void (*)(uint64_t,void*)){return 1;};
        assert(c.attach(api));
        XiaohuPresent p{};
        auto wait=[&](auto predicate) {
            auto deadline=GetTickCount64()+5000;
            do {
                ++p.frame; p.timestamp_ns+=16666667; present(&p);
                if(predicate()) return;
                Sleep(1);
            } while(GetTickCount64()<deadline);
            fprintf(stderr,"Editing timed out: %s\n",s.status.c_str());
            assert(false);
        };
        wait([&]{return s.clips.size()==1;});
        auto clip=s.clips[0].id;
        assert(s.clips[0].durationSeconds==5);
        const auto& preview=*s.clips[0].preview;
        assert(preview.rgba[preview.width*(preview.height/2)+preview.width/2]==0xfffa6408);
        c.submit({A::toggleEditor});
        c.submit({A::openClip,clip});
        wait([&]{return !s.cameraTargets.empty();});
        auto original=s.cameraTargets.front().entity.id;
        assert((*s.cameraTargets.front().position)[1]==14);
        c.submit({A::stepFrame,clip,0,1});
        wait([&]{return s.playheadSeconds==.75;});
        assert(s.cameraTargets.front().entity.id!=original);
        c.submit({A::setFavourite,clip,0,1});
        c.submit({A::setTrimStart,clip,0,.25});
        c.submit({A::addMarker,clip,0,1});
        c.submit({A::saveClip,clip});
        wait([&]{return s.clips[0].favourite && s.markers.size()==1;});
        c.submit({A::openClip,clip});
        c.submit({A::newProject});
        wait([&]{return s.activeProject && !s.activeClip;});
        auto project=s.activeProject;
        c.submit({A::appendSegment,clip,0,0,{},project});
        wait([&]{return s.segments.size()==1;});
        auto seg=s.segments[0].id;
        c.submit({A::openSegment,0,0,0,{},project,seg});
        wait([&]{return s.activeSegment==seg && s.markers.size()==1;});
        auto mark=s.markers[0]; mark.camera=ui::Camera::free; mark.blend=ui::Blend::dolly;
        c.submit({A::changeMarker,clip,mark.id,0,mark,project,seg});
        c.submit({A::addMarker,clip,0,3,{},project,seg});
        wait([&]{return s.markers.size()==2;});
        mark=s.markers[1]; mark.camera=ui::Camera::free; mark.position[0]=20;
        c.submit({A::changeMarker,clip,mark.id,0,mark,project,seg});
        c.submit({A::seek,clip,0,2,{},project,seg});
        c.submit({A::setTrimStart,clip,0,.5,{},project,seg});
        ui::Command title{A::addCue,clip,0,0,{},project,seg};
        title.cue={format::CueKind::title,500,1500,"Lap one"};
        c.submit(title);
        ui::Command mix{A::setProjectAudio};
        mix.project=project; mix.projectAudio.duck_music=true;
        ui::Command hdr{A::selectExportPreset};
        hdr.preset=exporting::Preset::av1Hdr10;
        c.submit(hdr);
        c.submit(mix);
        c.submit({A::exportProject,0,0,0,{},project});
        wait([&]{return library->requestedExport.has_value();});
        assert(library->requestedExport->activeProject==project);
        assert(library->requestedExport->projectAudio.duck_music);
        assert(library->requestedExport->exportPreset==exporting::Preset::av1Hdr10);
        c.submit({A::splitSegment,clip,0,2.5,{},project,seg});
        c.submit({A::saveProject,0,0,0,{},project});
        wait([&]{return s.segments.size()==2 && s.projectAudio.duck_music;});
        freecam::camera::Viewport view{{{1,0,0},{0,1,0},{0,0,1},{}},{1000,.1f,60,1.77f}};
        assert(c.prepare_view(view,freecam::camera::title_hash,{}, {},.016f));
        assert(view.matrix[3][0]>9.9f && view.matrix[3][0]<10.1f);
        c.submit({A::openProject,0,0,0,{},project});
        wait([&]{return !s.activeClip;});
        c.submit({A::openSegment,0,0,0,{},project,s.segments[1].id});
        wait([&]{return s.activeClip==clip;});
        assert(s.trimStartSeconds==2.5 && s.cues.size()==1 && s.cues[0].text=="Lap one");
        assert(overlay::cue_composition(s.cues,700000).text.size()==1);
        assert(s.markers.size()==2 && s.projectAudio.duck_music);
        assert(s.projectDocument && s.projectDocument->clips.size()==2);
        auto first=s.segments.front().id,second=s.segments.back().id;
        c.submit({A::openSegment,0,0,0,{},project,first});
        wait([&]{return s.activeSegment==first;});
        ui::Command dissolve{A::addCue,clip,0,0,{},project,first};
        dissolve.cue={format::CueKind::dissolve,2400,2500,{}};
        c.submit(dissolve);
        c.submit({A::seek,clip,0,2.49,{},project,first});
        c.submit({A::togglePlayback,clip});
        wait([&]{return s.activeSegment==second && s.playing;});
        // Pause referencing the previous segment (simulating crossing a boundary in flight) must pause cleanly.
        c.submit({A::togglePlayback,clip,0,-1.,{},project,first});
        wait([&]{return !s.playing && s.activeSegment==second;});
        assert(s.status.find("Select the clip again") == std::string::npos);
        // Hotkey toggle (value=0) referencing the previous segment must also pause cleanly after crossing.
        c.submit({A::openSegment,0,0,0,{},project,first});
        wait([&]{return s.activeSegment==first && !s.playing;});
        c.submit({A::seek,clip,0,2.49,{},project,first});
        c.submit({A::togglePlayback,clip,0,1.,{},project,first});
        wait([&]{return s.activeSegment==second && s.playing;});
        c.submit({A::togglePlayback,clip,0,0.,{},project,first});
        wait([&]{return !s.playing && s.activeSegment==second;});
        assert(s.status.find("Select the clip again") == std::string::npos);
        std::vector<format::Cue> stored;
        assert(format::read_cues(s.projectDocument->clips.front().edits,stored));
        assert(overlay::cue_composition(stored,2450000).transitions.front().kind==overlay::TransitionKind::Dissolve);
        // Undo on the film page: the title goes and the mark set before it stays. The title used to
        // be no step of its own there, and went together with the one before it.
        const auto titles=[&]{ return std::count_if(s.cues.begin(),s.cues.end(),[](auto& q){return q.kind==format::CueKind::title;}); };
        c.submit({A::openSegment,0,0,0,{},project,first});
        wait([&]{return s.activeSegment==first;});
        const auto had=titles();
        ui::Command film{A::addMark}; film.project=project; film.value=1;
        c.submit(film);
        wait([&]{return s.film.marks.size()==1;});
        ui::Command late{A::addCue,clip,0,0,{},project,first};
        late.cue={format::CueKind::title,600,900,"Second title"};
        c.submit(late);
        wait([&]{return titles()==had+1;});
        film.action=A::undoFilm; film.value=0;
        c.submit(film);
        wait([&]{return titles()==had;});
        assert(s.film.marks.size()==1);
        film.action=A::redoFilm;
        c.submit(film);
        wait([&]{return titles()==had+1;});
        film.action=A::undoFilm;
        c.submit(film);
        wait([&]{return titles()==had;});
        // A name that differs in its capitals only is another name.
        ui::Command rename{A::renameProject}; rename.project=project; rename.text="lap ONE";
        c.submit(rename);
        wait([&]{return s.projects.size()==1 && s.projects[0].name=="lap ONE";});
        rename.text="Lap one";
        c.submit(rename);
        wait([&]{return s.projects.size()==1 && s.projects[0].name=="Lap one";});
        assert(s.projects[0].id==project && s.activeProject==project);
        // The next clip of the film is gone from the folder: the film ends and says which one it was.
        // It stood still for good, with the editor put away.
        const auto lost=root/"clips"/"second.vclip";
        fs::copy_file(path,lost);
        c.submit({A::refreshMovies});
        wait([&]{return s.clips.size()==2;});
        const auto other=s.clips[0].name=="second.vclip" ? s.clips[0].id : s.clips[1].id;
        const auto parts=s.segments.size();
        c.submit({A::appendSegment,other,0,0,{},project});
        wait([&]{return s.segments.size()==parts+1 && s.film.length>0;});
        fs::remove(lost);
        ui::Command play{A::playFilm}; play.project=project; play.value=s.segments.back().filmStart-.3;
        c.submit(play);
        wait([&]{return s.status.find("Could not open project clip second.vclip")!=std::string::npos;});
        wait([&]{return !s.film.playing && !s.playing;});
        film.action=A::undoFilm; film.value=0;
        c.submit(film);
        wait([&]{return s.segments.size()==parts;});
        ui::Command grade{A::setExportGrade}; grade.exportGrade={fx::Look::warm,.5f};
        c.submit(grade);
        c.submit({A::openClip,clip});
        wait([&]{return !s.activeProject;});
        assert(s.exportGrade.look==fx::Look::warm && s.trimStartSeconds==.25 && s.markers.size()==1 && s.cues.empty());
        format::Clip saved;
        assert(format::load(path,saved,error) && saved.tracks[0].payload==format::Bytes({5,6,7}));
        c.submit({A::archiveClip,clip});
        wait([&]{return s.clips.empty();});
        assert(!fs::exists(path));
    }
    fs::remove_all(root);
}
