// SPDX-License-Identifier: GPL-3.0-only
#include "audio_mix.hpp"
#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace replay::exporting {
namespace fs = std::filesystem;
namespace {
void add_file(std::vector<std::wstring>& args, const fs::path& path, bool game) {
    auto file = path;
    std::wstring demux = L"wav";
    if (!game) {
        if (GetDriveTypeW(path.root_path().c_str()) == DRIVE_REMOTE)
            throw std::invalid_argument("Music on a mapped network drive is unsupported");
        file = fs::canonical(path);
        auto drive = GetDriveTypeW(file.root_path().c_str());
        if ((drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_CDROM) ||
            !fs::is_regular_file(file))
            throw std::invalid_argument("Music must be a regular file on a local drive");
        auto ext = file.extension().wstring();
        std::transform(ext.begin(),ext.end(),ext.begin(),[](wchar_t c){
            return c >= L'A' && c <= L'Z' ? wchar_t(c+32) : c;
        });
        if (ext != L".wav" && ext != L".mp3" && ext != L".flac" && ext != L".ogg")
            throw std::invalid_argument("Music must be WAV, MP3, FLAC or Ogg audio");
        demux = ext.substr(1);
    }
    args.insert(args.end(),{L"-protocol_whitelist",L"file",L"-f",demux,L"-i",file.native()});
}
}

void append_mix_inputs(std::vector<std::wstring>& args, const Settings& s, const fs::path& work) {
    format::validate_audio_mix(s.audio);
    std::ostringstream g;
    g.imbue(std::locale::classic());
    unsigned input = 1;
    const char* stereo = "aresample=48000,aformat=sample_fmts=fltp:channel_layouts=stereo,asetpts=PTS-STARTPTS";
    if (!s.audioWav.empty()) {
        add_file(args,s.audioWav,true);
        g << '[' << input++ << ":a:0]" << stereo << ",apad";
    } else {
        g << "anullsrc=r=48000:cl=stereo";
    }
    const auto& keys = s.audio.game_gain;
    if (!keys.empty()) {
        g << ",asetnsamples=n=48,volume='(" << keys.front().gain_percent;
        for (size_t i=1; i<keys.size(); ++i) {
            auto a = keys[i-1], b = keys[i];
            g << "+(" << int(b.gain_percent)-int(a.gain_percent)
              << ")*clip((1000*t-" << a.time_ms << ")/" << b.time_ms-a.time_ms << ",0,1)";
        }
        g << ")/100':eval=frame";
    }
    bool duck = s.audio.duck_music && !s.audioWav.empty() && !s.audio.music.empty();
    if (duck) g << ",asplit[side]";
    g << "[game];\n";
    for (size_t i=0; i<s.audio.music.size(); ++i) {
        const auto& t = s.audio.music[i];
        add_file(args,fs::u8path(t.file),false);
        g << '[' << input++ << ":a:0]" << stereo
          << ",atrim=start_sample=" << uint64_t(t.source_ms)*48 << ":end_sample="
          << (uint64_t(t.source_ms)+t.duration_ms)*48 << ",asetpts=PTS-STARTPTS,volume=" << t.gain_percent << "/100";
        if (t.fade_in_ms) g << ",afade=t=in:ss=0:ns=" << t.fade_in_ms*48;
        if (t.fade_out_ms) g << ",afade=t=out:ss=" << (t.duration_ms-t.fade_out_ms)*48 << ":ns=" << t.fade_out_ms*48;
        g << ",adelay=" << t.start_ms << ":all=1[m" << i << "];\n";
    }
    if (!s.audio.music.empty()) {
        for (size_t i=0; i<s.audio.music.size(); ++i) g << "[m" << i << ']';
        g << "amix=inputs=" << s.audio.music.size() << ":normalize=0";
        if (duck) g << "[bed];[bed][side]sidechaincompress=threshold=0.08:ratio=8:attack=10:release=200";
        g << "[music];[game][music]amix=inputs=2:duration=first:normalize=0";
    } else {
        g << "[game]anull";
    }
    g << ",atrim=duration=" << std::fixed << static_cast<double>(s.frames)*s.fpsDenominator/s.fpsNumerator << "[mix]";
    std::ofstream filter(work / L"mix.ffgraph",std::ios::binary);
    filter << g.str();
    filter.close();
    if (!filter) throw std::runtime_error("Cannot write project audio filter");
    args.insert(args.end(),{L"-filter_complex_script",L"mix.ffgraph",L"-map",L"0:v:0"});
}
}
