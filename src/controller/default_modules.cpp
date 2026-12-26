// SPDX-License-Identifier: GPL-3.0-only
#include "recording_modules.hpp"

std::unique_ptr<replay::controller::Modules> replay::controller::make_modules() {
    auto modules = std::make_unique<RecordingModules>(default_clip_directory(), replay::resolve_local_recording_epoch());
    modules->recover_takes();
    return modules;
}
