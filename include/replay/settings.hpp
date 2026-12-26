// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "input.hpp"
#include <filesystem>
#include <string>
namespace replay::settings {
inline constexpr const char *languages[] = {"en", "de", "es",    "es-MX", "fr", "it",    "ja",
                                            "ko", "pl", "pt-BR", "ru",    "tr", "zh-CN", "zh-TW"};
inline constexpr const char *codecs[] = {
    "H264Nvenc", "HevcNvenc", "Av1Nvenc", "H264Amf", "HevcAmf", "Av1Amf", "H264Qsv", "HevcQsv",
    "Av1Qsv",    "H264Cpu",   "HevcCpu",  "Av1Cpu",  "ProRes",  "Dnxhr",  "Ffv1",    "Png"};
inline constexpr const char *qualities[] = {"Low", "Medium", "High", "Ultra"};
inline constexpr const char *motionBlurs[] = {
    "Off", "Crisp (90 deg)", "Cinema (180 deg)", "Smooth (270 deg)", "Heavy (360 deg)"};
inline constexpr const char *letterboxes[] = {"Off", "2.39:1", "2.00:1", "1.85:1"};
inline constexpr const char *filmGrains[] = {"Off", "Light", "Medium", "Heavy"};
inline constexpr const char *recIndicators[] = {"Normal", "Brief", "Off"};
inline constexpr const char *commands[] = {
    "Editor",    "Help",         "Record",    "SaveBuffer", "FreeCamera", "Export", "PlayPause",
    "FrameBack", "FrameForward", "SpeedDown", "SpeedUp",    "HideUI",     "Stop",   "SaveStill"};
static_assert(std::size(commands) == input::default_bindings.size());
struct Values {
    input::Bindings bindings = input::default_bindings;
    // bufferSeconds 0 switches the rolling record off.
    int fps = 60, codec = 0, bufferSeconds = 60, capturePercent = 100, previewPercent = 100;
    std::string language = "en";
    float lookSensitivity = 1.0f;
    bool invertLookY = false;
    float flightSpeed = 5.0f;
    float flightSmoothing = 1.0f;
    int sceneMaxPeds = 8;
    int sceneMaxVehicles = 8;
    int sceneMaxProps = 16;
    int quality = 2;          // 0=Low, 1=Medium, 2=High, 3=Ultra
    int motionBlur = 0;       // 0=Off, 1..4=90..360 deg
    int letterbox = 0;        // 0=Off, 1=2.39:1, 2=2.00:1, 3=1.85:1
    int filmGrain = 0;        // 0=Off, 1=Light, 2=Medium, 3=Heavy
    bool exportChapters = true;
    int bufferMegabytes = 0;  // Memory for the rolling record, 0 = by the PC's memory
    int uiScalePercent = 100; // 80..125
    int recIndicator = 0;     // 0=Normal, 1=Brief, 2=Off
    int exportPreset = 1;     // exporting::Preset, 1 = 1080p60
    int greetings = 0;        // starts that showed which keys to press, 0..3
    bool guideDone = false;   // the first-run guide was finished or closed
};
enum class Result { ok, missing, invalid, unsupported, io };
bool valid(const Values &);
bool same(const Values &, const Values &);
// The player's Windows language where there is a catalogue for it, else English.
std::string choose_language(const std::string &locale);
Result load(const std::filesystem::path &, Values &);
Result save(const std::filesystem::path &, const Values &);
} // namespace replay::settings
