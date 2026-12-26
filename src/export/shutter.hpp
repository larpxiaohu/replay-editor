// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// A camera shutter from several rendered moments: their light is averaged, not their
// code values, so a bright lamp leaves a bright streak instead of a grey one.
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace replay::exporting {
class Shutter {
public:
    void clear() { samples_ = 0; }
    unsigned samples() const { return samples_; }
    // 8 bit sRGB with four channels, or 16 bit PQ with three.
    void add(const std::vector<uint8_t>& frame, bool pq) {
        const size_t values = pq ? frame.size() / 2 : frame.size();
        if (!samples_) { sum_.assign(values, 0); pq_ = pq; }
        if (sum_.size() != values || pq_ != pq) return;
        ++samples_;
        if (pq) {
            for (size_t i = 0; i < values; ++i) {
                uint16_t code;
                std::memcpy(&code, frame.data() + i * 2, 2);
                sum_[i] += code;
            }
            return;
        }
        const auto& light = toLight();
        for (size_t i = 0; i < values; ++i) sum_[i] += light[frame[i]];
    }
    void resolve(std::vector<uint8_t>& frame) {
        if (!samples_) return;
        const uint32_t half = samples_ / 2;
        if (pq_) {
            frame.resize(sum_.size() * 2);
            for (size_t i = 0; i < sum_.size(); ++i) {
                const auto code = static_cast<uint16_t>((sum_[i] + half) / samples_);
                std::memcpy(frame.data() + i * 2, &code, 2);
            }
        } else {
            const auto& code = toCode();
            frame.resize(sum_.size());
            for (size_t i = 0; i < sum_.size(); ++i) frame[i] = code[(sum_[i] + half) / samples_];
            for (size_t i = 3; i < frame.size(); i += 4) frame[i] = 255;
        }
        samples_ = 0;
    }
private:
    static double linear(double v) { return v <= .04045 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4); }
    static const std::array<uint16_t, 256>& toLight() {
        static const auto table = [] {
            std::array<uint16_t, 256> t{};
            for (size_t i = 0; i < t.size(); ++i) t[i] = static_cast<uint16_t>(std::lround(linear(i / 255.) * 65535));
            return t;
        }();
        return table;
    }
    // Exact inverse for equal samples: every code covers the light nearest to it.
    static const std::vector<uint8_t>& toCode() {
        static const auto table = [] {
            std::vector<uint8_t> t(65536);
            const auto& light = toLight();
            unsigned code = 0;
            for (unsigned i = 0; i < t.size(); ++i) {
                while (code < 255 && 2 * i > unsigned(light[code]) + light[code + 1]) ++code;
                t[i] = static_cast<uint8_t>(code);
            }
            return t;
        }();
        return table;
    }
    std::vector<uint32_t> sum_;
    unsigned samples_ = 0;
    bool pq_ = false;
};
}
