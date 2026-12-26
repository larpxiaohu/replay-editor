// SPDX-License-Identifier: GPL-3.0-only
#include "replay/clip_format.hpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace replay::format;
namespace fs = std::filesystem;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)

namespace {
void checksum(Bytes& b) {
    std::uint64_t h = 14695981039346656037ull;
    for (std::size_t i=0; i<b.size()-8; ++i) h = (h ^ b[i]) * 1099511628211ull;
    for (unsigned i=0; i<8; ++i) b[b.size()-8+i] = std::uint8_t(h >> (i*8));
}
void run(const fs::path& dir) {
    const Track audio{fourcc('A','U','D','0'), 2, {0,1,255}};
    const Track camera{fourcc('C','A','M','R'), 1, {7}};
    Clip c{1234,{audio,camera}};
    Bytes good, again;
    std::string error;
    const Bytes empty_v1{'V','C','L','P',1,0,0,0,0,0,0,0,0,0,0,0,131,36,152,206,106,174,243,198};
    CHECK(encode(Clip{},good,error) && good==empty_v1);
    CHECK(encode(c,good,error));
    CHECK(good[0]=='V' && good[1]=='C' && good[4]==1 && good[6]==0xd2 && good[7]==4);
    Clip copy;
    CHECK(decode(good,copy,error));
    CHECK(copy.duration_ms==1234 && copy.tracks.size()==2);
    CHECK(copy.tracks[0].version==2 && copy.tracks[0].payload==audio.payload);
    CHECK(encode(copy,again,error) && good==again);

    auto refuse = [&](Bytes b) {
        Clip old{17,{camera}};
        CHECK(!decode(b,old,error) && !error.empty());
        CHECK(old.duration_ms==17 && old.tracks.size()==1 && old.tracks[0].tag==camera.tag);
    };
    for (std::size_t n=0; n<good.size(); ++n) refuse(Bytes(good.begin(),good.begin()+n));
    auto b = good;
    b[4]=2; checksum(b); refuse(b);
    b=good; b[4]=3; checksum(b); refuse(b);
    b=good; b[30]^=1; refuse(b); // damaged payload
    b=good; b[14]=129; checksum(b); refuse(b);
    b=good; b[29]=255; checksum(b); refuse(b); // 64-bit length exceeds input
    b=good; b[20]=0; b[21]=0; checksum(b); refuse(b);
    b=good; for (unsigned i=0;i<4;++i) b[33+i]=b[16+i];
    checksum(b); refuse(b); // valid checksum, duplicate tag
    b=good; b.insert(b.end()-8,0); checksum(b); refuse(b);
    c.tracks.push_back(audio);
    CHECK(!encode(c,again,error) && again==good);
    c.tracks.pop_back();

    const auto path = dir / L"clip.vclip";
    CHECK(save(path,c,error) && load(path,copy,error));
    c.duration_ms=999;
    CHECK(save(path,c,error) && load(path,copy,error) && copy.duration_ms==999);
    c.tracks.push_back(audio);
    CHECK(!save(path,c,error) && load(path,copy,error) && copy.duration_ms==999);
    c.tracks.pop_back();

    Project p{u8"Montage \u2605",{{"CLIP.VcLiP",1234,0,1234,{}},
                                  {"clip.vclip",1234,200,900,{camera}}}};
    {
        Project mixed = p, restored;
        mixed.audio.music = {{u8"E:/Music/Caf\u00e9.wav",100,75,250,10,25,50}};
        mixed.audio.game_gain = {{0,100},{400,50}};
        mixed.audio.duck_music = true;
        CHECK(encode(mixed,good,error) && good[4]==2 && decode(good,restored,error));
        CHECK(encode(restored,again,error) && again==good);
        CHECK(restored.audio.music[0].file==mixed.audio.music[0].file && restored.audio.duck_music);
        mixed.audio.music[0].file="https://example.invalid/music.wav";
        CHECK(!encode(mixed,again,error) && again==good);
        mixed=restored; mixed.audio.game_gain[1].time_ms=0;
        CHECK(!encode(mixed,again,error));
        mixed=restored; mixed.audio.music[0].fade_out_ms=241;
        CHECK(!encode(mixed,again,error));

        // Verify VPRJ v3 authored audio lanes round-trip and validation, while keeping v1/v2 readable.
        Project v3 = restored;
        v3.audio.score_lane = {85, false, false, 50, 75, 25};
        v3.audio.ambience_lane = {60, false, true, 100, 120, 10};
        v3.audio.effects_lane = {150, true, false, 0, 20, 40};
        v3.audio.ambience = {{u8"E:/Audio/Rain_Loop.ogg", 0, 1200, 100, 900, 150, 20, 30, 80}};
        v3.audio.effects = {{u8"E:/Audio/Click.flac", 300, 10, 0, 5, 15, 120}};
        Bytes v3_bytes;
        Project v3_restored;
        CHECK(encode(v3, v3_bytes, error) && v3_bytes[4] == 3 && decode(v3_bytes, v3_restored, error));
        CHECK(encode(v3_restored, again, error) && again == v3_bytes);
        CHECK(v3_restored.audio.score_lane == v3.audio.score_lane);
        CHECK(v3_restored.audio.ambience_lane == v3.audio.ambience_lane);
        CHECK(v3_restored.audio.effects_lane == v3.audio.effects_lane);
        CHECK(v3_restored.audio.ambience.size() == 1 && v3_restored.audio.ambience[0].crossfade_ms == 150);
        CHECK(v3_restored.audio.effects.size() == 1 && v3_restored.audio.effects[0].start_ms == 300);
        CHECK(fits_additional_entry(v3, {"clip.vclip", 100, 0, 100, {}}, error));

        // Old v2 bytes still open into default v3 lane settings.
        Project from_v2;
        CHECK(decode(good, from_v2, error));
        CHECK(from_v2.audio.score_lane.is_default() && from_v2.audio.ambience.empty() && from_v2.audio.effects.empty());

        // Reject invalid v3 settings.
        Project bad_v3 = v3;
        bad_v3.audio.ambience[0].crossfade_ms = 401; // > (900 - 100) / 2
        CHECK(!encode(bad_v3, again, error));
        bad_v3 = v3;
        bad_v3.audio.score_lane.duck_game_percent = 101;
        CHECK(!encode(bad_v3, again, error));
        bad_v3 = v3;
        bad_v3.audio.effects[0].file = "http://example.invalid/sfx.wav";
        CHECK(!encode(bad_v3, again, error));
        auto bad_ver = v3_bytes;
        bad_ver[4] = 4; checksum(bad_ver);
        CHECK(!decode(bad_ver, v3_restored, error));
    }
    Project q;
    CHECK(encode(p,good,error) && decode(good,q,error));
    CHECK(q.clips[0].file == "CLIP.VcLiP");
    CHECK(q.name==p.name && q.clips.size()==2 && q.clips[0].edits.empty());
    CHECK(q.clips[1].in_ms==200 && q.clips[1].edits[0].payload==camera.payload);
    CHECK(encode(q,again,error) && again==good);
    const auto proj_path = dir / L"project.vproj";
    CHECK(save(proj_path,p,error) && load(proj_path,q,error));
    CHECK(!load(path,q,error) && q.name==p.name);
    for (const char* name : {"../clip.vclip","..\\clip.vclip","C:clip.vclip","NUL.foo.vclip",
                             "x\x01.vclip","LPT1.vclip","clip.txt","\xff.vclip"}) {
        p.clips[0].file=name;
        CHECK(!encode(p,again,error) && again==good);
    }
    b=good;
    b[12+p.name.size()]='/'; // first character of the clip leaf becomes a separator
    checksum(b);
    CHECK(!decode(b,q,error) && q.clips.size()==2);
    p.clips[0].file="clip.vclip";
    p.clips[1].out_ms=1235;
    CHECK(!encode(p,again,error));
    p.clips[1].out_ms=200;
    CHECK(!encode(p,again,error));
    p.clips.resize(513);
    CHECK(!encode(p,again,error));
    p.clips={{"clip.vclip",1800001,0,1800001,{}}};
    CHECK(!encode(p,again,error));
    p.clips.clear();
    CHECK(encode(p,again,error) && decode(again,q,error) && q.clips.empty());

    std::ofstream(path,std::ios::binary|std::ios::trunc) << "damaged";
    CHECK(!load(path,copy,error) && copy.duration_ms==999);
    CHECK(!save(dir,c,error) && fs::is_directory(dir));
    for (const auto& entry : fs::directory_iterator(dir))
        CHECK(entry.path()==path || entry.path()==proj_path);
}
}

int main() {
    // The build directory is the test's working directory, including under CTest.
    const auto dir = fs::current_path()/("clip-format-"+std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        CHECK(fs::create_directory(dir));
        run(dir);
        fs::remove(dir/"clip.vclip");
        fs::remove(dir/"project.vproj");
        fs::remove(dir);
        std::cout << "clip and project format tests passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << " (test directory " << dir << ")\n";
        return 1;
    }
}
