// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "replay/export.hpp"
#include <vector>

namespace replay::exporting {
// Add independent local-file inputs and the filter graph. Input zero is piped video.
void append_mix_inputs(std::vector<std::wstring>& args, const Settings&,
                       const std::filesystem::path& work);
}
