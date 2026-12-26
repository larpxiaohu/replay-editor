// SPDX-License-Identifier: GPL-3.0-only
// Three steps: how much louder every band of the sound gets from one moment to the next,
// the tempo that repeats best in that, and the chain of beats that fits both at once.
#include "replay/beats.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numeric>

namespace replay::audio {
namespace {
constexpr unsigned window = 1024, hop = 240;       // 21 ms seen, every 5 ms
constexpr double step_seconds = double(hop) / rate; // 0.005
constexpr unsigned bands = 24;
constexpr double pi = 3.14159265358979323846;

struct Fft {
    std::array<std::complex<float>, window / 2> turn;
    std::array<uint16_t, window> order;
    std::array<float, window> shape;
    Fft() {
        for (unsigned i = 0; i < window / 2; ++i)
            turn[i] = std::polar(1.f, float(-2 * pi * i / window));
        unsigned bits = 0;
        while ((1u << bits) < window) ++bits;
        for (unsigned i = 0; i < window; ++i) {
            unsigned r = 0;
            for (unsigned b = 0; b < bits; ++b) if (i >> b & 1) r |= 1u << (bits - 1 - b);
            order[i] = uint16_t(r);
            shape[i] = float(.5 - .5 * std::cos(2 * pi * i / window));
        }
    }
    void run(std::array<std::complex<float>, window>& a) const {
        for (unsigned len = 2; len <= window; len *= 2) {
            const unsigned half = len / 2, stride = window / len;
            for (unsigned i = 0; i < window; i += len)
                for (unsigned k = 0; k < half; ++k) {
                    const auto u = a[i + k];
                    const auto w = turn[k * stride], x = a[i + k + half];
                    const std::complex<float> v{x.real() * w.real() - x.imag() * w.imag(),
                                                x.real() * w.imag() + x.imag() * w.real()};
                    a[i + k] = u + v;
                    a[i + k + half] = u - v;
                }
        }
    }
};

struct Rise {
    std::vector<float> all, bass; // how much louder it got; how loud the lowest bands are
};

// Edges of the bands in lines of the transform: even in pitch above 200 Hz.
std::array<unsigned, bands + 1> band_edges() {
    std::array<unsigned, bands + 1> edges{};
    const auto mel = [](double hz) { return 2595 * std::log10(1 + hz / 700); };
    const double first = mel(30), last = mel(14000);
    for (unsigned i = 0; i <= bands; ++i) {
        const double hz = 700 * (std::pow(10, (first + (last - first) * i / bands) / 2595) - 1);
        edges[i] = unsigned(std::clamp(hz * window / rate, 1., window / 2. - 1));
        if (i && edges[i] <= edges[i - 1]) edges[i] = edges[i - 1] + 1;
    }
    return edges;
}

Rise rises(const Clip& clip, const std::atomic<bool>* stop) {
    static const Fft fft;
    static const auto edges = band_edges();
    const size_t frames = clip.stereo.size() / 2, count = frames / hop;
    Rise out;
    out.all.assign(count, 0.f);
    out.bass.assign(count, 0.f);
    std::array<float, bands> before{};
    std::array<std::complex<float>, window> work;
    for (size_t n = 0; n < count; ++n) {
        if (stop && n % 512 == 0 && stop->load()) return {};
        const int64_t first = int64_t(n * hop) - window / 2;
        for (unsigned i = 0; i < window; ++i) {
            const int64_t at = first + i;
            const float x = at < 0 || size_t(at) >= frames ? 0.f
                : (float(clip.stereo[size_t(at) * 2]) + clip.stereo[size_t(at) * 2 + 1]) * (1.f / 65536);
            work[fft.order[i]] = {x * fft.shape[i], 0.f};
        }
        fft.run(work);
        for (unsigned b = 0; b < bands; ++b) {
            float power = 0;
            for (unsigned k = edges[b]; k < edges[b + 1]; ++k) power += std::norm(work[k]);
            const float level = std::log1p(100.f * std::sqrt(power / (edges[b + 1] - edges[b])));
            const float up = std::max(0.f, level - before[b]);
            before[b] = level;
            if (b < 4) out.bass[n] += std::sqrt(power);
            if (n) out.all[n] += up;
        }
    }
    return out;
}

// Stand out from the neighbourhood, in units of the usual spread.
void sharpen(std::vector<float>& x) {
    const size_t reach = size_t(.4 / step_seconds), n = x.size();
    std::vector<double> sum(n + 1, 0.);
    for (size_t i = 0; i < n; ++i) sum[i + 1] = sum[i] + x[i];
    double square = 0;
    std::vector<float> y(n);
    for (size_t i = 0; i < n; ++i) {
        const size_t a = i > reach ? i - reach : 0, b = std::min(n, i + reach + 1);
        y[i] = std::max(0.f, x[i] - float((sum[b] - sum[a]) / double(b - a)));
        square += double(y[i]) * y[i];
    }
    const float spread = float(std::sqrt(square / std::max<size_t>(1, n)));
    if (spread > 1e-6f) for (auto& v : y) v = std::min(v / spread, 8.f);
    else std::fill(y.begin(), y.end(), 0.f);
    x.swap(y);
}

// The time between two beats, in steps of 5 ms.
double period_of(const std::vector<float>& x) {
    const size_t shortest = size_t(60 / 200. / step_seconds), longest = size_t(60 / 50. / step_seconds);
    const size_t farthest = std::min(longest * 4 + 2, x.size() / 2);
    if (farthest <= shortest + 2) return 0;
    std::vector<double> same(farthest + 1, 0.);
    for (size_t lag = shortest - 1; lag <= farthest; ++lag) {
        double sum = 0;
        for (size_t i = lag; i < x.size(); ++i) sum += double(x[i]) * x[i - lag];
        same[lag] = sum / double(x.size() - lag);
    }
    const auto around = [&](double lag) {
        // A slightly uneven player spreads the repeat over some steps.
        double best = 0;
        const int64_t at = std::llround(lag);
        for (int64_t i = at - 2; i <= at + 2; ++i)
            if (i > 0 && size_t(i) <= farthest) best = std::max(best, same[size_t(i)]);
        return best;
    };
    double best = 0, score = -1;
    for (size_t lag = shortest; lag <= std::min(longest, farthest - 1); ++lag) {
        const double octaves = std::log2(60 / (lag * step_seconds) / 118.);
        const double liked = std::exp(-.5 * (octaves / .9) * (octaves / .9));
        const double value = liked * (same[lag] + .5 * around(lag * 2.) + .25 * around(lag * 4.));
        if (value > score) { score = value; best = double(lag); }
    }
    if (score <= 0) return 0;
    // Between the steps: many beats later the repeat shows the tempo more exactly.
    for (double times : {2., 4.}) {
        const double middle = best * times;
        if (middle + 3 > double(farthest)) break;
        size_t top = size_t(std::llround(middle));
        const size_t reach = size_t(times);
        for (size_t i = size_t(std::llround(middle)) - reach; i <= size_t(std::llround(middle)) + reach; ++i)
            if (i < farthest && same[i] > same[top]) top = i;
        const double a = same[top - 1], b = same[top], c = same[top + 1], bend = a - 2 * b + c;
        best = (double(top) + (bend < 0 ? std::clamp(.5 * (a - c) / bend, -.5, .5) : 0.)) / times;
    }
    return best;
}
} // namespace

Waveform waveform(const Clip& clip) {
    Waveform out;
    constexpr size_t block = rate / Waveform::per_second * 2;
    out.peaks.reserve(clip.stereo.size() / block + 1);
    for (size_t i = 0; i < clip.stereo.size(); i += block) {
        int top = 0;
        for (size_t k = i; k < std::min(clip.stereo.size(), i + block); ++k)
            top = std::max(top, std::abs(int(clip.stereo[k])));
        out.peaks.push_back(uint8_t(std::min(255, top >> 7)));
    }
    return out;
}

BeatGrid find_beats(const Clip& clip, const std::atomic<bool>* stop) {
    BeatGrid grid;
    if (clip.stereo.size() / 2 < rate * 2) return grid;
    auto rise = rises(clip, stop);
    if (rise.all.empty()) return grid;
    sharpen(rise.all);
    const auto& x = rise.all;
    const size_t n = x.size();
    const double period = period_of(x);
    if (period <= 0 || (stop && stop->load())) return grid;

    // A beat a little beside its place still counts, so that the chain can follow the player.
    std::vector<float> soft(n);
    for (size_t i = 0; i < n; ++i) {
        float sum = 0;
        for (int k = -4; k <= 4; ++k) {
            const int64_t at = int64_t(i) + k;
            if (at >= 0 && size_t(at) < n) sum += x[size_t(at)] * std::exp(-.5f * (k / 1.6f) * (k / 1.6f));
        }
        soft[i] = sum;
    }
    constexpr double tight = 400;
    const size_t nearest = size_t(period * .6), farthest = size_t(period * 1.7);
    std::vector<float> penalty(farthest + 1, 0.f);
    for (size_t d = std::max<size_t>(1, nearest); d <= farthest; ++d) {
        const double off = std::log(double(d) / period);
        penalty[d] = float(-tight * off * off);
    }
    std::vector<float> total(n);
    std::vector<int64_t> previous(n, -1);
    for (size_t i = 0; i < n; ++i) {
        float best = 0;
        for (size_t d = std::max<size_t>(1, nearest); d <= farthest && d <= i; ++d) {
            const float value = total[i - d] + penalty[d];
            if (value > best) { best = value; previous[i] = int64_t(i - d); }
        }
        total[i] = soft[i] + best;
    }
    size_t last = n - 1;
    for (size_t i = n > size_t(period) + 1 ? n - size_t(period) - 1 : 0; i < n; ++i)
        if (total[i] > total[last]) last = i;
    std::vector<double> at;
    for (int64_t i = int64_t(last); i >= 0; i = previous[size_t(i)]) {
        double centre = double(i);
        // The exact moment: the middle of the rise around the chosen step.
        double weight = 0, sum = 0;
        for (int k = -3; k <= 3; ++k) {
            const int64_t j = i + k;
            if (j < 0 || size_t(j) >= n) continue;
            weight += x[size_t(j)];
            sum += x[size_t(j)] * k;
        }
        if (weight > .5) centre += sum / weight;
        at.push_back(std::max(0., centre * step_seconds));
        if (previous[size_t(i)] < 0) break;
    }
    std::reverse(at.begin(), at.end());
    if (at.size() < 4) return grid;

    // Does the music really repeat from beat to beat, two, three and four beats on? In rain
    // and speech a chain of beats can be found as well, but nothing comes back.
    double mean = 0, square = 0;
    for (float v : soft) { mean += v; square += double(v) * v; }
    mean /= double(n);
    const double spread = square / double(n) - mean * mean;
    double again = 0;
    for (int times = 1; times <= 4; ++times) {
        double best = -1;
        for (int k = -2; k <= 2; ++k) {
            const auto lag = size_t(std::llround(period * times) + k);
            if (lag + 1 >= n) continue;
            double sum = 0;
            for (size_t t = lag; t < n; ++t) sum += (soft[t] - mean) * (soft[t - lag] - mean);
            best = std::max(best, sum / double(n - lag));
        }
        again += best / 4;
    }
    again /= std::max(1e-9, spread);
    size_t even = 0;
    for (size_t i = 1; i < at.size(); ++i)
        even += std::abs((at[i] - at[i - 1]) / (period * step_seconds) - 1) < .12;
    grid.strength = float(std::clamp(again / .5, 0., 1.) * double(even) / double(at.size() - 1));
    if (again < .1) return grid; // a guess would only mislead

    std::vector<double> gaps;
    for (size_t i = 1; i < at.size(); ++i) gaps.push_back(at[i] - at[i - 1]);
    std::nth_element(gaps.begin(), gaps.begin() + gaps.size() / 2, gaps.end());
    // The median knows only steps; the whole length knows the tempo.
    const double usual = gaps[gaps.size() / 2];
    double sum = 0;
    size_t used = 0;
    for (double g : gaps) if (std::abs(g / usual - 1) < .08) { sum += g; ++used; }
    const double beat = used ? sum / double(used) : usual;
    grid.bpm = float(60 / beat);

    // Quiet openings and endings go on in the same step.
    while (at.front() - beat >= -.02) at.insert(at.begin(), std::max(0., at.front() - beat));
    const double length = double(clip.stereo.size() / 2) / rate;
    while (at.back() + beat <= length) at.push_back(at.back() + beat);

    // Which of four opens the bar: the bass is loudest and the change greatest there most often.
    // Bass against the usual bass of a beat, no beat counting more than three.
    std::vector<float> bass;
    for (double t : at) {
        const size_t c = std::min(n - 1, size_t(t / step_seconds + .5));
        bass.push_back(*std::max_element(rise.bass.begin() + (c > 4 ? c - 4 : 0), rise.bass.begin() + std::min(n, c + 11)));
    }
    const double usualBass = std::accumulate(bass.begin(), bass.end(), 0.) / double(bass.size()) + 1e-9;
    std::array<double, 4> lift{};
    std::array<unsigned, 4> many{};
    for (size_t i = 0; i < at.size(); ++i) {
        const size_t c = std::min(n - 1, size_t(at[i] / step_seconds + .5));
        float all = 0;
        for (size_t k = c > 4 ? c - 4 : 0; k <= std::min(n - 1, c + 4); ++k) all = std::max(all, x[k]);
        lift[i % 4] += std::min(3., bass[i] / usualBass) + .1 * all;
        ++many[i % 4];
    }
    for (unsigned i = 1; i < 4; ++i)
        if (many[i] && lift[i] / many[i] > lift[grid.bar] / std::max(1u, many[grid.bar]) * 1.02) grid.bar = i;
    grid.beats.assign(at.begin(), at.end());
    return grid;
}
}
