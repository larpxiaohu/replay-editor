// SPDX-License-Identifier: GPL-3.0-only
#include "recording_modules.hpp"
#include "export_timing.hpp"
#include "replay/marker_format.hpp"
#include "replay/movies.hpp"
#include "replay/audio.hpp"
#include "replay/stills.hpp"
#include "overlay/cue_composition.hpp"
#include "export/side_bars.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace replay::controller {
namespace {
namespace fs = std::filesystem;
struct Cut {
    fs::path file;
    ExportTiming timing;
    uint64_t start_us, end_us; // of the film
    std::vector<format::Cue> cues;
    bool cues_resolved{};
    uint64_t source_us() const { return uint64_t(std::llround(timing.start*1e6)); }
    uint64_t source_end_us() const { return uint64_t(std::llround(timing.end*1e6)); }
    // The moment of the clip shown at a moment of the film. Whole microseconds at normal speed.
    uint64_t source_at(uint64_t film_us) const {
        if (timing.plain()) return source_us() + (film_us-start_us);
        return std::min(source_end_us()-1, uint64_t(std::llround(timing.source((film_us-start_us)*1e-6)*1e6)));
    }
};
format::Clip load(const Cut& cut) {
    format::Clip clip;
    std::string error;
    if (!format::load(cut.file,clip,error)) throw std::runtime_error(error);
    if (cut.source_end_us() > uint64_t(clip.duration_ms)*1000)
        throw std::runtime_error("Clip duration changed since selection");
    return clip;
}
struct Pictures {
    std::vector<Cut> cuts;
    LocalRecordingEpoch query{};
    uint64_t session{};
    size_t loaded = SIZE_MAX;
    picture::Clip current;
    unsigned width{}, height{};
    size_t cached_cut = SIZE_MAX;
    bool cached_hdr = false;
    std::optional<uint64_t> cached_frame;
    std::vector<uint8_t> cached_pixels;
    size_t incoming_cut = SIZE_MAX;
    std::vector<uint8_t> incoming_pixels;
    fx::Grade grade{}; // laid under the titles
    double film_aspect{}, bar_aspect{};

    void check_session() const {
        if (!query || query() != session) throw std::runtime_error("Local replay session changed");
    }
    void select(size_t index) {
        if (loaded == index) return;
        auto clip = load(cuts[index]);
        if (!cuts[index].cues_resolved) {
            format::read_cues(clip.tracks, cuts[index].cues);
            cuts[index].cues_resolved = true;
        }
        for (const auto& track : clip.tracks) {
            if (track.tag != picture::Clip::tag) continue;
            if (auto pictures = picture::Clip::parse(track)) {
                if (!width) {
                    width = pictures->width();
                    height = pictures->height();
                }
                current = std::move(*pictures);
                loaded = index;
                cached_cut = SIZE_MAX;
                cached_frame.reset();
                return;
            }
        }
        throw std::runtime_error("Selected clip has no readable picture track");
    }
    void sample_cut_sdr(const Cut& cut, uint64_t source, std::vector<uint8_t>& output) const {
        auto clip = load(cut);
        for (const auto& track : clip.tracks) {
            if (track.tag != picture::Clip::tag) continue;
            if (auto pictures = picture::Clip::parse(track)) {
                auto window = pictures->sample(source);
                const uint8_t* pixels = window ? window->sample(source) : nullptr;
                const unsigned w = pictures->width(), h = pictures->height();
                if (pixels && w == width && h == height) {
                    output.assign(pixels, pixels + size_t(width) * height * 4);
                    return;
                }
                output.assign(size_t(width) * height * 4, 0);
                for (size_t i = 3; i < output.size(); i += 4) output[i] = 255;
                if (pixels && w && h) {
                    const unsigned fit_w = std::max(1u, std::min(width, unsigned(uint64_t(w) * height / h)));
                    const unsigned fit_h = std::max(1u, std::min(height, unsigned(uint64_t(h) * width / w)));
                    for (unsigned y = 0; y < fit_h; ++y) {
                        const auto* row = pixels + size_t(y * h / fit_h) * w * 4;
                        auto* dest = output.data() + (size_t(y + (height - fit_h) / 2) * width + (width - fit_w) / 2) * 4;
                        for (unsigned x = 0; x < fit_w; ++x)
                            std::copy_n(row + size_t(x * w / fit_w) * 4, 4, dest + x * 4);
                    }
                }
                return;
            }
        }
    }
    void read(uint64_t pts, std::vector<uint8_t>& output, bool hdr) {
        check_session();
        // Titles are drawn in SDR. Say so at the first picture instead of leaving them out.
        if (hdr && std::any_of(cuts.begin(),cuts.end(),[](const Cut& c){ return !c.cues.empty(); }))
            throw std::runtime_error("An HDR film cannot have titles or transitions. Remove them or choose another export preset.");
        // The last frame of the film may reach past the cut: hold the last moment.
        if (!cuts.empty() && pts >= cuts.back().end_us && pts-cuts.back().end_us < 1000000) pts = cuts.back().end_us-1;
        const auto it = std::upper_bound(cuts.begin(),cuts.end(),pts,
            [](uint64_t t,const Cut& c){ return t<c.end_us; });
        if (it == cuts.end()) throw std::runtime_error("Picture outside project duration");
        select(size_t(it-cuts.begin()));
        const auto source = it->source_at(pts);
        const auto frameTime = current.frame_time(source);
        if (cached_cut == loaded && cached_hdr == hdr && cached_frame == frameTime && !cached_pixels.empty()) {
            output = cached_pixels;
        } else {
            std::vector<uint8_t> native;
            std::optional<playback::FrameClip> window;
            const uint8_t* pixels = nullptr;
            const unsigned stride = hdr ? 6 : 4;
            if (hdr) {
                if (!current.hdr()) throw std::runtime_error("HDR export requires native HDR pictures");
                if (current.read_hdr(source,native)) pixels = native.data();
            } else {
                window = current.sample(source);
                if (window) pixels = window->sample(source);
            }
            if (frameTime && !pixels)
                throw std::runtime_error("Failed to decode recorded picture frame");
            const unsigned w=current.width(), h=current.height();
            if (pixels && w == width && h == height) {
                if (hdr) output = std::move(native);
                else output.assign(pixels,pixels+size_t(width)*height*stride);
            } else {
                // Keep the canvas and clock fixed when a cut changes size or has a gap.
                output.assign(size_t(width)*height*stride,0);
                if (!hdr) for (size_t i=3; i<output.size(); i+=4) output[i]=255;
                if (pixels) {
                    const unsigned fit_w=std::max(1u,std::min(width,unsigned(uint64_t(w)*height/h)));
                    const unsigned fit_h=std::max(1u,std::min(height,unsigned(uint64_t(h)*width/w)));
                    for (unsigned y=0; y<fit_h; ++y) {
                        const auto* row=pixels+size_t(y*h/fit_h)*w*stride;
                        auto* dest=output.data()+(size_t(y+(height-fit_h)/2)*width+(width-fit_w)/2)*stride;
                        for (unsigned x=0; x<fit_w; ++x)
                            std::copy_n(row+size_t(x*w/fit_w)*stride,stride,dest+x*stride);
                    }
                }
            }
            if (!hdr && fx::gradeNeedsLut(grade)) {
                const unsigned bar = exporting::findSideBars(output, width, height);
                stills::apply_grade(output, grade);
                exporting::keepSideBarsBlack(output, width, height, bar);
            }
            cached_cut = loaded;
            cached_hdr = hdr;
            cached_frame = frameTime;
            cached_pixels = output;
        }
        if (!hdr && !cuts[loaded].cues.empty()) {
            std::vector<uint8_t> incoming;
            const auto comp = overlay::cue_composition(cuts[loaded].cues, source);
            if (!comp.transitions.empty() &&
                comp.transitions.front().kind == overlay::TransitionKind::Dissolve &&
                loaded + 1 < cuts.size()) {
                // The next clip stands still while it fades in: read it once, not once a frame.
                if (incoming_cut != loaded + 1) {
                    incoming_pixels.clear();
                    sample_cut_sdr(cuts[loaded + 1], cuts[loaded + 1].source_us(), incoming_pixels);
                    stills::apply_grade(incoming_pixels, grade);
                    incoming_cut = loaded + 1;
                }
                incoming = incoming_pixels;
            }
            stills::compose_cues(output, width, height, cuts[loaded].cues, source,
                                 incoming.empty() ? nullptr : &incoming,
                                 overlay::visible_part(width, height, 0, film_aspect, bar_aspect));
        }
    }

    void audio_track(const fs::path& work, fs::path& wav) const {
        const auto path = work/L"recorded.wav";
        TimelineWave film(path);
        for (const auto& cut : cuts) {
            check_session();
            auto clip = load(cut);
            audio::Clip pcm;
            for (const auto& track : clip.tracks) {
                if (track.tag != game_audio_tag) continue;
                std::istringstream wave(std::string(track.payload.begin(),track.payload.end()),std::ios::binary);
                if (track.version != 1 || !audio::Clip::read_wave(wave,pcm))
                    throw std::runtime_error("Invalid game audio track");
                break;
            }
            film.add(pcm,cut.timing,cut.end_us*audio::rate/1000000,[this]{ check_session(); });
        }
        if (film.finish()) wav=path;
    }
};
}

// Camera markers of a project clip: being edited, saved in the project, or the clip's own.
static std::vector<ui::Marker> segment_markers(const ui::Snapshot& model, size_t index, const fs::path& clips,
                                               const ProjectMedia* media) {
    if (model.segments[index].id == model.activeSegment) return model.markers;
    std::optional<format::MarkerPath> path;
    std::string error;
    if (model.projectDocument && index < model.projectDocument->clips.size())
        format::read_marker_path(model.projectDocument->clips[index], path, error);
    if (!path && media) {
        const auto it = media->find(clips / fs::u8path(model.segments[index].name).filename());
        if (it != media->end()) path = it->second.markers;
    }
    return path ? std::move(path->markers) : std::vector<ui::Marker>{};
}

std::optional<PlaybackExport> RecordingModules::playback_export(const ui::Command& cmd,
                                                               const ui::Snapshot& model, unsigned) {
    auto media=std::make_shared<Pictures>();
    media->query=epoch_;
    media->session=epoch_ ? epoch_() : 0;
    if (!media->session || !directory_.is_absolute()) return {};
    uint64_t duration=0;
    const bool still = cmd.action == ui::Action::exportClip && cmd.value == 1.0;
    const double speed = still ? 1 : std::max(1, model.exportSpeed);
    auto add=[&](ui::Id id,double first,double last,const std::vector<ui::Marker>& markers) {
        const auto it=std::find_if(model.clips.begin(),model.clips.end(),[&](const auto& c){return c.id==id;});
        if (it==model.clips.end()) return false;
        const auto file=fs::u8path(it->name);
        if (file!=file.filename() || file.extension()!=L".vclip") return false;
        if (last<0) last=it->durationSeconds;
        if (!std::isfinite(first) || !std::isfinite(last) || first<0 || first>=last ||
            last>UINT32_MAX*.001) return false;
        const auto from=uint64_t(std::llround(first*1e6)), to=uint64_t(std::llround(last*1e6));
        if (from>=to) return false;
        ExportTiming timing{first,last,speed,markers};
        // Markers that leave the speed alone need no time map.
        if (std::abs(timing.duration()*speed-(last-first))<1e-9) timing.markers.clear();
        const auto length = timing.plain() ? to-from : uint64_t(std::llround(std::max(0.,timing.duration())*1e6));
        if (!length || length>UINT64_MAX-duration) return false;
        media->cuts.push_back({directory_/file,std::move(timing),duration,duration+length});
        duration+=length;
        return true;
    };
    if (cmd.action==ui::Action::exportProject && cmd.project && cmd.project==model.activeProject) {
        for (size_t i = 0; i < model.segments.size(); ++i) {
            const auto& segment = model.segments[i];
            if (!add(segment.clip,segment.inSeconds,segment.outSeconds,segment_markers(model,i,directory_,projectMedia.get()))) return {};
            auto& cut = media->cuts.back();
            if (segment.id == model.activeSegment) {
                cut.cues = model.cues;
                cut.cues_resolved = true;
            } else if (model.projectDocument && i < model.projectDocument->clips.size() &&
                       format::read_cues(model.projectDocument->clips[i].edits, cut.cues)) {
                cut.cues_resolved = true;
            }
        }
    } else if (cmd.action==ui::Action::exportClip && cmd.clip && cmd.clip==model.activeClip) {
        if (!add(cmd.clip,model.trimStartSeconds,model.trimEndSeconds,model.markers)) return {};
        auto& cut = media->cuts.back();
        cut.cues = model.cues;
        cut.cues_resolved = true;
    } else return {};
    if (!duration) return {};
    const auto& preset = exporting::presets.at(static_cast<size_t>(model.exportPreset));
    media->film_aspect = preset.width && preset.height ? double(preset.width) / preset.height : 0;
    media->bar_aspect = exporting::barAspect(exportDefaults.letterbox);
    PlaybackExport source;
    // Cues not known yet (they are in the clip) count as titles.
    source.graded = fx::gradeNeedsLut(model.exportGrade) && std::any_of(media->cuts.begin(), media->cuts.end(),
        [](const Cut& cut) { return !cut.cues_resolved || !cut.cues.empty(); });
    if (source.graded) media->grade = model.exportGrade;
    source.duration_us=duration;
    for (const auto& cut : media->cuts) source.cutStarts_us.push_back(cut.start_us);
    source.outputDirectory=movies::exports_directory(directory_.parent_path());
    source.openPictures=[media, still](const fs::path& work,fs::path& wav) {
        media->check_session();
        uint64_t totalCovered = 0;
        uint64_t totalRange = 0;
        bool allHdr = !media->cuts.empty();
        for (size_t i = 0; i < media->cuts.size(); ++i) {
            media->select(i);
            allHdr = allHdr && media->current.hdr();
            const auto& cut = media->cuts[i];
            const uint64_t cutLen = cut.source_end_us() - cut.source_us();
            if (still) {
                if (!media->current.frame_time(cut.source_us()))
                    throw std::runtime_error("No recorded picture at playhead");
                totalCovered = 1;
                totalRange = 1;
                break;
            }
            const auto cov = media->current.coverage(cut.source_us(), cut.source_us() + cutLen);
            totalCovered += cov.covered_us;
            totalRange += cutLen;
        }
        if (!totalCovered)
            throw std::runtime_error("Selected export range has no recorded picture");
        media->select(0);
        media->audio_track(work,wav);
        exporting::PictureInput input{media->width,media->height,
            [media](uint64_t pts,std::vector<uint8_t>& rgba){media->read(pts,rgba,false);}};
        if (allHdr)
            input.readHdr = [media](uint64_t pts,std::vector<uint8_t>& rgb){media->read(pts,rgb,true);};
        if (totalRange > 0 && totalCovered < totalRange) {
            const double pct = std::min(99.9, 100.0 * double(totalCovered) / double(totalRange));
            char msg[160];
            std::snprintf(msg, sizeof(msg),
                "Selected range has picture gaps (%.1f%% covered; missing intervals render black).", pct);
            input.warning = msg;
        }
        return input;
    };
    // Stored frames have their own presentation clock and require no title stepping.
    source.clock={[media]{return media->query()==media->session;},
        [media](unsigned,unsigned){return media->query()==media->session;},[]{}};
    return source;
}
}
