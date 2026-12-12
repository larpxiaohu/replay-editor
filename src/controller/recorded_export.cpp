// SPDX-License-Identifier: GPL-3.0-only
#include "recording_modules.hpp"
#include "replay/audio.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace replay::controller {
namespace {
namespace fs = std::filesystem;
struct Cut {
    fs::path file;
    uint64_t source_us, start_us, end_us;
};
format::Clip load(const Cut& cut) {
    format::Clip clip;
    std::string error;
    if (!format::load(cut.file,clip,error)) throw std::runtime_error(error);
    if (cut.source_us + cut.end_us-cut.start_us > uint64_t(clip.duration_ms)*1000)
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

    void check_session() const {
        if (!query || query() != session) throw std::runtime_error("Local replay session changed");
    }
    void select(size_t index) {
        if (loaded == index) return;
        auto clip = load(cuts[index]);
        for (const auto& track : clip.tracks) {
            if (track.tag != picture::Clip::tag) continue;
            if (auto pictures = picture::Clip::parse(track)) {
                if (!width) {
                    width = pictures->width();
                    height = pictures->height();
                }
                current = std::move(*pictures);
                loaded = index;
                return;
            }
        }
        throw std::runtime_error("Selected clip has no readable picture track");
    }
    void read(uint64_t pts, std::vector<uint8_t>& output, bool hdr) {
        check_session();
        const auto it = std::upper_bound(cuts.begin(),cuts.end(),pts,
            [](uint64_t t,const Cut& c){ return t<c.end_us; });
        if (it == cuts.end()) throw std::runtime_error("Picture outside project duration");
        select(size_t(it-cuts.begin()));
        const auto source = it->source_us + pts-it->start_us;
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
        const unsigned w=current.width(), h=current.height();
        if (pixels && w == width && h == height) {
            if (hdr) output = std::move(native);
            else output.assign(pixels,pixels+size_t(width)*height*stride);
            return;
        }
        // Keep the canvas and clock fixed when a cut changes size or has a gap.
        output.assign(size_t(width)*height*stride,0);
        if (!hdr) for (size_t i=3; i<output.size(); i+=4) output[i]=255;
        if (!pixels) return;
        const unsigned fit_w=std::max(1u,std::min(width,unsigned(uint64_t(w)*height/h)));
        const unsigned fit_h=std::max(1u,std::min(height,unsigned(uint64_t(h)*width/w)));
        for (unsigned y=0; y<fit_h; ++y) {
            const auto* row=pixels+size_t(y*h/fit_h)*w*stride;
            auto* dest=output.data()+(size_t(y+(height-fit_h)/2)*width+(width-fit_w)/2)*stride;
            for (unsigned x=0; x<fit_w; ++x)
                std::copy_n(row+size_t(x*w/fit_w)*stride,stride,dest+x*stride);
        }
    }

    void audio_track(const fs::path& work, fs::path& wav) const {
        const auto path = work/L"recorded.wav";
        std::ofstream stream(path,std::ios::binary);
        stream.exceptions(std::ios::badbit | std::ios::failbit);
        audio::Clip{}.write_wave(stream);
        std::array<int16_t,8192> samples{};
        uint64_t total = 0;
        bool audible = false;
        for (const auto& cut : cuts) {
            check_session();
            auto clip = load(cut);
            audio::Clip pcm;
            for (const auto& track : clip.tracks) {
                if (track.tag != game_audio_tag) continue;
                std::istringstream wave(std::string(track.payload.begin(),track.payload.end()),std::ios::binary);
                if (track.version != 1 || !audio::Clip::read_wave(wave,pcm))
                    throw std::runtime_error("Invalid game audio track");
                audible = true;
                break;
            }
            const uint64_t end = cut.end_us*audio::rate/1000000;
            if (end > (UINT32_MAX-36)/4) throw std::runtime_error("Audio exceeds RIFF duration limit");
            // Sparse silence when a segment has no game audio.
            if (pcm.stereo.empty()) {
                stream.seekp(44+std::streamoff(end)*4);
                total=end;
                continue;
            }
            double pos = double(cut.source_us)*audio::rate/1000000.;
            while (total < end) {
                check_session();
                const auto count = size_t(std::min<uint64_t>(end-total,samples.size()/2));
                pos = pcm.render(pos,1,samples.data(),count);
                stream.write(reinterpret_cast<const char*>(samples.data()),count*4);
                total+=count;
            }
        }
        stream.close();
        if (!audible) return;
        const uint32_t bytes=uint32_t(total*4), riff=bytes+36;
        fs::resize_file(path,uint64_t(bytes)+44);
        std::fstream header(path,std::ios::in|std::ios::out|std::ios::binary);
        header.exceptions(std::ios::badbit | std::ios::failbit);
        header.seekp(4); header.write(reinterpret_cast<const char*>(&riff),4);
        header.seekp(40); header.write(reinterpret_cast<const char*>(&bytes),4);
        header.close();
        wav=path;
    }
};
}

std::optional<PlaybackExport> RecordingModules::playback_export(const ui::Command& cmd,
                                                               const ui::Snapshot& model, unsigned) {
    auto media=std::make_shared<Pictures>();
    media->query=epoch_;
    media->session=epoch_ ? epoch_() : 0;
    if (!media->session || !directory_.is_absolute()) return {};
    uint64_t duration=0;
    auto add=[&](ui::Id id,double first,double last) {
        const auto it=std::find_if(model.clips.begin(),model.clips.end(),[&](const auto& c){return c.id==id;});
        if (it==model.clips.end()) return false;
        const auto file=fs::u8path(it->name);
        if (file!=file.filename() || file.extension()!=L".vclip") return false;
        if (last<0) last=it->durationSeconds;
        if (!std::isfinite(first) || !std::isfinite(last) || first<0 || first>=last ||
            last>UINT32_MAX*.001) return false;
        const auto from=uint64_t(std::llround(first*1e6)), to=uint64_t(std::llround(last*1e6));
        if (from>=to || to-from>UINT64_MAX-duration) return false;
        media->cuts.push_back({directory_/file,from,duration,duration+(to-from)});
        duration+=to-from;
        return true;
    };
    if (cmd.action==ui::Action::exportProject && cmd.project && cmd.project==model.activeProject) {
        for (const auto& segment : model.segments)
            if (!add(segment.clip,segment.inSeconds,segment.outSeconds)) return {};
    } else if (cmd.action==ui::Action::exportClip && cmd.clip && cmd.clip==model.activeClip) {
        if (!add(cmd.clip,model.trimStartSeconds,model.trimEndSeconds)) return {};
    } else return {};
    if (!duration) return {};
    PlaybackExport source;
    source.duration_us=duration;
    source.outputDirectory=directory_.parent_path()/L"exports";
    source.openPictures=[media](const fs::path& work,fs::path& wav) {
        media->check_session();
        media->select(0);
        media->audio_track(work,wav);
        exporting::PictureInput input{media->width,media->height,
            [media](uint64_t pts,std::vector<uint8_t>& rgba){media->read(pts,rgba,false);}};
        if (media->current.hdr())
            input.readHdr = [media](uint64_t pts,std::vector<uint8_t>& rgb){media->read(pts,rgb,true);};
        return input;
    };
    // Stored frames have their own presentation clock and require no title stepping.
    source.clock={[media]{return media->query()==media->session;},
        [media](unsigned,unsigned){return media->query()==media->session;},[]{}};
    return source;
}
}
