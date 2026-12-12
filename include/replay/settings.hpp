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
inline constexpr const char *commands[] = {
    "Editor",    "Help",         "Record",    "SaveBuffer", "FreeCamera", "Export", "PlayPause",
    "FrameBack", "FrameForward", "SpeedDown", "SpeedUp",    "HideUI",     "Stop"};
static_assert(std::size(commands) == input::default_bindings.size());
struct Values {
    input::Bindings bindings = input::default_bindings;
    int fps = 60, codec = 0, bufferSeconds = 60, capturePercent = 100, previewPercent = 100;
    std::string language = "en";
};
enum class Result { ok, missing, invalid, unsupported, io };
bool valid(const Values &);
Result load(const std::filesystem::path &, Values &);
Result save(const std::filesystem::path &, const Values &);
} // namespace replay::settings
