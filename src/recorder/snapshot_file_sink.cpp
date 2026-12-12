// SPDX-License-Identifier: GPL-3.0-only
#include "replay/snapshot_file_sink.hpp"
#include "replay/clip_format.hpp"
#include <algorithm>
#include <utility>
#include <cstring>
#include <new>

namespace replay {
namespace {
class FileSink final : public ClipSink {
    SnapshotCommit submit_;
    std::uint64_t origin_{}, end_{};
    std::size_t budget_;
    format::Clip clip_;
public:
    FileSink(SnapshotCommit submit, std::size_t budget)
        : submit_(std::move(submit)), budget_(budget) {}
    void set_origin(std::uint64_t us) override { origin_ = end_ = us; }
    void set_end(std::uint64_t end) override {
        if (end >= origin_) {
            end_ = end;
            auto span = end - origin_;
            clip_.duration_ms = std::max(clip_.duration_ms, span / 1000 + (span % 1000 != 0));
        }
    }
    bool begin() override try {
        clip_ = {};
        clip_.tracks.push_back({format::fourcc('S','N','A','P'), 1, {}});
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }
    bool append(std::uint64_t us, const std::uint8_t* data, std::size_t size) override try {
        if (clip_.tracks.empty() || (size && !data)) return false;
        auto& payload = clip_.tracks.front().payload;
        const auto remaining = budget_ - payload.size();
        if (remaining < 12 || size > remaining-12 || size > UINT32_MAX) return false;
        const auto offset = payload.size();
        if (12 + size > payload.max_size() - offset) return false;
        payload.resize(offset + 12 + size);
        auto* frame = payload.data() + offset;
        for (unsigned i = 0; i < 8; ++i) frame[i] = static_cast<std::uint8_t>(us >> (8*i));
        for (unsigned i = 0; i < 4; ++i) frame[8+i] = static_cast<std::uint8_t>(size >> (8*i));
        if (size) std::memcpy(frame + 12, data, size);
        clip_.duration_ms = std::max<std::uint64_t>(1, us/1000 + (us%1000 != 0));
        return true;
    } catch (const std::bad_alloc&) {
        abort();
        return false;
    }
    bool commit() override {
        return !clip_.tracks.empty() && submit_(origin_, end_, std::move(clip_));
    }
    void abort() noexcept override { clip_ = {}; }
};
}

std::unique_ptr<ClipSink> make_snapshot_file_sink(std::filesystem::path destination,
                                                  std::size_t payload_budget) {
    return make_snapshot_sink([path = std::move(destination)](std::uint64_t, std::uint64_t, format::Clip&& clip) {
        std::string error;
        return format::save(path, clip, error);
    }, payload_budget);
}

std::unique_ptr<ClipSink> make_snapshot_sink(SnapshotCommit submit, std::size_t payload_budget) {
    return std::make_unique<FileSink>(std::move(submit), payload_budget);
}
}
