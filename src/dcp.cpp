#include "dcp.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <deque>
#include <limits>
#include <numbers>
#include <utility>

namespace nadirstation::dcp {
namespace {

using IQ = std::complex<float>;
constexpr float pi = std::numbers::pi_v<float>;
constexpr float unavailable = std::numeric_limits<float>::quiet_NaN();
constexpr int narrowFft = 128;
constexpr int bitRate = 100;
constexpr int demodRate = 4800;
constexpr int bitSamples = demodRate / bitRate;
constexpr int phaseStep = 4;
constexpr int phaseCount = bitSamples / phaseStep;
constexpr int carrierWindow = 960;
constexpr int carrierHop = 480;
constexpr int maxCarriers = 24;
constexpr int maxBytes = 649;
// CGMS International DCS Users’ Guide, Annex 2. Words are in transmission order.
constexpr auto syncWord = 0x44d7u;
constexpr auto eotWord = 0x105da9e3u;
constexpr auto addressMask = 0x7fffffffu;
constexpr std::uint64_t syncAndAddressMask = (1ull << 46) - 1;
constexpr std::uint32_t addressPolynomial = 0x769;

float db(float p) { return 10.0f * std::log10(std::max(p, 1e-20f)); }

bool validAddress(std::uint32_t value) {
    std::uint32_t remainder = value;
    for (int bit = 30; bit >= 10; --bit) {
        if (remainder & (1u << bit)) remainder ^= addressPolynomial << (bit - 10);
    }
    return value != 0 && remainder == 0;
}

class Fft {
public:
    explicit Fft(int size) : reverse_(size), roots_(size / 2) {
        for (int i = 1; i < size; ++i)
            reverse_[i] = (reverse_[i / 2] >> 1) | ((i & 1) ? size / 2 : 0);
        for (int i = 0; i < size / 2; ++i)
            roots_[i] = std::polar(1.0f, -2.0f * pi * float(i) / float(size));
    }

    void transform(std::span<IQ> data, bool inverse = false) const {
        const int size = int(data.size());
        for (int i = 0; i < size; ++i) {
            const auto rev = reverse_[i];
            if (i < rev) std::swap(data[i], data[rev]);
        }
        for (int width = 2; width <= size; width *= 2) {
            const int half = width / 2;
            const int step = size / width;
            for (int i = 0; i < size; i += width) {
                for (int k = 0; k < half; ++k) {
                    const IQ root = inverse ? std::conj(roots_[k * step]) : roots_[k * step];
                    const IQ odd = data[i + k + half] * root;
                    const IQ even = data[i + k];
                    data[i + k] = even + odd;
                    data[i + k + half] = even - odd;
                }
            }
        }
    }

private:
    std::vector<int> reverse_;
    std::vector<IQ> roots_;
};

struct Phase {
    std::uint64_t word = 0;
    std::deque<float> history;
};

struct Header {
    int phase = -1;
    double time = 0.0;
    std::uint32_t addressWord = 0;
    bool inverted = false;
    float quality = 0.0f;
    float ebn0 = unavailable;
};

class Track {
public:
    Track(int bin, double binHz)
        : bin(bin), binHz(binHz), samples_(carrierWindow), prefix_(carrierWindow + 1) {}

    int bin;
    double binHz;
    double lastPeak = 0.0;
    float peakScore = 0.0f;
    std::array<IQ, narrowFft / 2> overlap{};
    bool hasOverlap = false;

    bool receiving() const { return activePhase_ >= 0 || pending_.phase >= 0; }

    Carrier summary() const {
        Carrier c;
        c.offsetHz = double(bin) * binHz + frequency_;
        c.cn = cn_;
        c.ebn0 = ebn0_;
        c.synchronized = receiving();
        if (!points_.empty()) {
            float power = 0.0f;
            for (const auto& pt : points_) power += std::norm(pt);
            const float scale = std::sqrt(power / float(points_.size()));
            if (scale > 1e-8f) {
                c.points.assign(points_.begin(), points_.end());
                for (auto& z : c.points) z /= scale;
            }
        }
        return c;
    }

    void add(IQ value, std::int64_t ordinal, double subRate,
             const Fft& fft, std::vector<Report>& reports) {
        if (first_) {
            next_ = static_cast<std::int64_t>(std::ceil(double(ordinal) * demodRate / subRate));
            first_ = false;
        } else {
            while (double(next_) * subRate / demodRate <= double(ordinal)) {
                const auto fraction = float(double(next_) * subRate / demodRate - double(ordinal - 1));
                if (narrow_.empty()) narrowFirst_ = next_;
                narrow_.push_back(previous_ + (value - previous_) * fraction);
                ++next_;
            }
        }
        previous_ = value;
        while (narrow_.size() >= carrierWindow) block(fft, reports, false);
    }

    void finish(const Fft& fft, std::vector<Report>& reports) {
        if (narrow_.size() > carrierWindow / 3)
            block(fft, reports, true);
        if (activePhase_ >= 0) finishReport(reports, false);
    }

    void publishPartial(std::vector<Report>& reports) {
        if (activePhase_ < 0) return;
        // Hold a marker-sized tail until it can be distinguished from payload.
        const auto bytes = payloadBits_ >= 31 ? (payloadBits_ - 31) / charBits : 0;
        if (bytes == lastPublished_) return;
        const auto count = std::min(bytes, std::size_t(maxBytes));
        Report r = report_;
        r.cn = cn_;
        r.payload.assign(data_.begin(), data_.begin() + count);
        reports.push_back(std::move(r));
        lastPublished_ = bytes;
    }

private:
    static constexpr int fftSize = 2048;
    static constexpr int side = (carrierWindow - carrierHop) / 2;
    static constexpr int charBits = 8;

    void block(const Fft& fft, std::vector<Report>& reports, bool final) {
        const auto n = std::min(std::size_t(carrierWindow), narrow_.size());
        std::fill(spectrum_.begin(), spectrum_.end(), IQ{});
        for (std::size_t i = 0; i < n; ++i)
            spectrum_[i] = narrow_[i] * (0.5f - 0.5f * std::cos(2.0f * pi * float(i) / float(n - 1)));
        fft.transform(spectrum_);
        const float binWidth = float(demodRate) / fftSize;
        const auto power = [this](int i) { return std::norm(spectrum_[i & (fftSize - 1)]); };
        const int near = int(std::lround(frequency_ / binWidth));
        const int halfSearch = initialized_ && signalPresent_ ? 12 : 80;
        const int middle = initialized_ && signalPresent_ ? near : 0;
        int strongest = middle;
        for (int i = middle - halfSearch; i <= middle + halfSearch; ++i) {
            if (power(i) > power(strongest)) strongest = i;
        }
        if (!final) {
            const float left = db(power(strongest - 1)), center = db(power(strongest));
            const float right = db(power(strongest + 1)), curvature = left - 2 * center + right;
            const float sub = curvature < -0.01f ? std::clamp(0.5f * (left - right) / curvature, -.5f, .5f) : 0.f;
            const float measured = (float(strongest) + sub) * binWidth;
            if (std::abs(measured) < 220.0f) frequency_ = measured;
            float inBand = 0.0f, noise = 0.0f;
            const int pass = int(300.0f / binWidth);
            const int lo = int(590.0f / binWidth), hi = int(890.0f / binWidth);
            for (int j = -pass; j <= pass; ++j) inBand += power(strongest + j);
            for (int j = lo; j <= hi; ++j) noise += power(strongest + j) + power(strongest - j);
            const float floor = noise / float(2 * (hi - lo + 1));
            const float excess = inBand / (float(2 * pass + 1) * std::max(floor, 1e-15f)) - 1;
            const float estimate = db(std::max(excess, 0.01f));
            cn_ = initialized_ ? 0.55f * cn_ + 0.45f * estimate : estimate;
            signalPresent_ = cn_ > 0.0f;
            initialized_ = true;
        }
        const IQ step = std::polar(1.0f, -2.0f * pi * frequency_ / demodRate);
        IQ oscillator{1.0f, 0.0f};
        prefix_[0] = {};
        for (std::size_t i = 0; i < n; ++i) {
            samples_[i] = oscillator * narrow_[i];
            prefix_[i + 1] = prefix_[i] + samples_[i];
            oscillator *= step;
        }
        const int stop = final ? int(n) : side + carrierHop;
        for (int i = side; i < stop; ++i) {
            constexpr int radius = 104;
            const int low = i - radius;
            const int high = std::min(i + radius + 1, int(n));
            const IQ lo = prefix_[high] - prefix_[low];
            const IQ point = samples_[i] * std::conj(lo) / std::max(std::abs(lo), 1e-8f);
            consume(point, narrowFirst_ + i, reports);
        }
        if (activePhase_ >= 0 && !signalPresent_) {
            quietBlocks_ += 1;
            if (quietBlocks_ >= 16) finishReport(reports, false);
        } else {
            quietBlocks_ = 0;
        }
        const auto used = std::min(narrow_.size(), std::size_t(carrierHop));
        narrow_.erase(narrow_.begin(), narrow_.begin() + used);
        narrowFirst_ += static_cast<std::int64_t>(used);
    }

    void consume(IQ point, std::int64_t tick, std::vector<Report>& reports) {
        const auto index = std::size_t(tick % bitSamples);
        const auto midpoint = (index + bitSamples / 2) % bitSamples;
        older_ += symbols_[midpoint] - symbols_[index];
        newer_ += point - symbols_[midpoint];
        symbols_[index] = point;
        if (index % phaseStep != 0) return;
        const int phase = int(index / phaseStep);
        const float soft = (older_ - newer_).imag();
        const auto phaseTime = double(tick + 1) / demodRate;
        if (pending_.phase >= 0 && phaseTime - pending_.time > .006) {
            report_ = {};
            report_.address = pending_.addressWord >> 10;
            report_.addressWord = pending_.addressWord;
            report_.syncSeconds = pending_.time - .46;
            report_.offsetHz = double(bin) * binHz + frequency_;
            report_.cn = cn_;
            report_.ebn0 = ebn0_ = pending_.ebn0;
            activePhase_ = pending_.phase;
            inverted_ = pending_.inverted;
            pending_ = {};
            data_.clear();
            lastPublished_ = std::size_t(-1);
            payloadBits_ = 0;
            payloadShift_ = 0;
            publishPartial(reports);
        }
        if (activePhase_ == phase) {
            if (points_.size() >= 360) {
                points_.pop_front();
                points_.pop_front();
            }
            points_.push_back(older_ / float(bitSamples / 2));
            points_.push_back(newer_ / float(bitSamples / 2));
            const bool bit = (soft > 0.0f) != inverted_;
            if (payloadBits_ % charBits == 0) data_.push_back(0);
            if (bit) data_.back() |= std::uint8_t(1u << (payloadBits_ % charBits));
            ++payloadBits_;
            payloadShift_ = ((payloadShift_ << 1) | std::uint32_t(bit)) & addressMask;
            if (payloadBits_ >= 31 && (payloadBits_ - 31) % charBits == 0 && payloadShift_ == eotWord)
                finishReport(reports, true);
            else if (payloadBits_ >= std::size_t(maxBytes * charBits + 31))
                finishReport(reports, false);
        }

        auto& track = timings_[phase];
        track.history.push_back(soft);
        if (track.history.size() > 46 + 250) track.history.pop_front();
        track.word = ((track.word << 1) | std::uint64_t(soft > 0.0f)) & syncAndAddressMask;
        if (activePhase_ >= 0 || track.history.size() < 46 + 128 || !signalPresent_) return;
        const auto marker = std::uint32_t(track.word >> 31);
        const bool inverse = marker == (syncWord ^ 0x7fffu);
        if (marker != syncWord && !inverse) return;
        const auto word = std::uint32_t(track.word) & addressMask;
        const auto normalized = inverse ? word ^ addressMask : word;
        if (!validAddress(normalized)) return;

        float sum = 0.0f, power = 0.0f;
        int matched = 0;
        const auto count = int(track.history.size()) - 46;
        for (int i = 0; i < count; ++i) {
            const float s = (i & 1) ? -track.history[i] : track.history[i];
            matched += s > 0.0f;
            sum += s;
            power += s * s;
        }
        if (std::max(matched, count - matched) * 10 < count * 9) return;
        const float mean = sum / float(count);
        const float variance = std::max(power / float(count) - mean * mean, 1e-10f);
        const float quality = std::abs(mean);
        if (pending_.phase < 0 || quality > pending_.quality)
            pending_ = {phase, phaseTime, normalized, inverse, quality, db(mean * mean / (2.0f * variance))};
    }

    std::size_t completeBytes(bool eot) const {
        if (eot) return (payloadBits_ - 31) / charBits;
        return payloadBits_ / charBits;
    }

    void finishReport(std::vector<Report>& reports, bool eot) {
        const auto bytes = std::min(completeBytes(eot), std::size_t(maxBytes));
        report_.payload.assign(data_.begin(), data_.begin() + bytes);
        report_.final = true;
        report_.endMarker = eot;
        reports.push_back(std::move(report_));
        activePhase_ = -1;
        quietBlocks_ = 0;
    }

    bool first_ = true;
    std::int64_t next_ = 0;
    std::int64_t narrowFirst_ = 0;
    IQ previous_{};
    std::vector<IQ> narrow_;
    std::vector<IQ> samples_;
    std::vector<IQ> prefix_;
    std::array<IQ, fftSize> spectrum_{};
    bool initialized_ = false;
    bool signalPresent_ = false;
    float frequency_ = 0.0f;
    float cn_ = unavailable;
    float ebn0_ = unavailable;
    int quietBlocks_ = 0;
    std::array<IQ, bitSamples> symbols_{};
    IQ older_{}, newer_{};
    std::array<Phase, phaseCount> timings_{};
    Header pending_;
    int activePhase_ = -1;
    bool inverted_ = false;
    Report report_;
    std::vector<std::uint8_t> data_;
    std::size_t payloadBits_ = 0;
    std::uint32_t payloadShift_ = 0;
    std::size_t lastPublished_ = 0;
    std::deque<IQ> points_;
};

} // namespace

struct Decoder::State {
    explicit State(double s)
        : rate(s), size(std::clamp(int(std::exp2(std::round(std::log2(s / 92.0)))), 1024, 65536)),
          binHz(s / size), wide(size), narrow(narrowFft), carrier(2048),
          fftData(size), filter(size), average(size), peaks(size) {
        input.reserve(size * 2);
        for (int i = 0; i < size; ++i)
            filter[i] = .5f - .5f * std::cos(2.0f * pi * float(i) / float(size));
        for (int i = 0; i < narrowFft; ++i) {
            const auto signedBin = i < narrowFft / 2 ? i : i - narrowFft;
            const double hz = std::abs(double(signedBin) * binHz);
            const auto t = float(std::clamp((hz - 920.0) / 850.0, 0.0, 1.0));
            taper[i] = .5f + .5f * std::cos(pi * t);
        }
    }

    void scan(double now) {
        const int band = int(.45 * size);
        std::vector<std::pair<float, int>> found;
        for (int i = -band + 50; i < band - 50; ++i) {
            if (std::abs(i) <= 2) continue;
            const int k = i & (size - 1);
            const float value = std::max(average[k], peaks[k] * .15f);
            if (value < peaks[(k + 1) & (size - 1)] * .15f ||
                value < peaks[(k - 1) & (size - 1)] * .15f ||
                value < average[(k + 1) & (size - 1)] ||
                value < average[(k - 1) & (size - 1)]) continue;
            std::array<float, 48> local{};
            for (int j = 0; j < 24; ++j) {
                local[j] = average[(k - j - 9) & (size - 1)];
                local[j + 24] = average[(k + j + 9) & (size - 1)];
            }
            auto mid = local.begin() + local.size() / 2;
            std::nth_element(local.begin(), mid, local.end());
            const float score = value / std::max(*mid, 1e-12f);
            if (score > 6.3f) found.emplace_back(score, i);
        }
        std::sort(found.begin(), found.end(), std::greater<>());
        std::erase_if(tracks, [now](const Track& it) {
            return now - it.lastPeak > 3.2 && !it.receiving();
        });
        for (const auto& [score, bin] : found) {
            const auto it = std::find_if(tracks.begin(), tracks.end(), [bin](const Track& t) {
                return std::abs(t.bin - bin) <= 4;
            });
            if (it != tracks.end()) {
                it->peakScore = it->lastPeak == now ? std::max(it->peakScore, score) : score;
                it->lastPeak = now;
                continue;
            }
            if (tracks.size() == maxCarriers) {
                const auto weakest = std::min_element(tracks.begin(), tracks.end(), [now](const Track& a, const Track& b) {
                    const auto priority = [now](const Track& t) {
                        return t.receiving() ? 1e9f : t.peakScore / (1.0f + float(now - t.lastPeak));
                    };
                    return priority(a) < priority(b);
                });
                if (weakest->receiving() || now - weakest->lastPeak < .24 ||
                    score < 1.6f * weakest->peakScore / (1.0f + float(now - weakest->lastPeak))) continue;
                tracks.erase(weakest);
            }
            tracks.emplace_back(bin, binHz);
            tracks.back().lastPeak = now;
            tracks.back().peakScore = score;
        }
    }

    void work(Update& out) {
        const double now = double(block * std::int64_t(size / 2)) / rate;
        for (int i = 0; i < size; ++i)
            fftData[i] = input[i] * filter[i];
        wide.transform(fftData);
        for (int i = 0; i < size; ++i) {
            const float p = std::norm(fftData[i]);
            average[i] += 0.14f * (p - average[i]);
            peaks[i] = std::max(p, .962f * peaks[i]);
        }
        if (now >= nextScan && block > 0) {
            scan(now);
            nextScan = now + .12;
        }

        std::array<IQ, narrowFft> channel{};
        for (auto& track : tracks) {
            for (int i = 0; i < narrowFft; ++i) {
                const int offset = i < narrowFft / 2 ? i : i - narrowFft;
                channel[i] = fftData[(track.bin + offset) & (size - 1)] * taper[i];
            }
            narrow.transform(channel, true);
            const float gain = ((block & 1) && (track.bin & 1) ? -1.0f : 1.0f) / float(size);
            if (track.hasOverlap) {
                for (int i = 0; i < narrowFft / 2; ++i)
                    track.add(track.overlap[i] + channel[i] * gain, block * (narrowFft / 2) + i,
                              binHz * narrowFft, carrier, out.reports);
            }
            for (int i = 0; i < narrowFft / 2; ++i)
                track.overlap[i] = channel[i + narrowFft / 2] * gain;
            track.hasOverlap = true;
        }
        ++block;
        if (now >= nextPublish) {
            out.carriers.clear();
            out.carriersUpdated = true;
            for (auto& track : tracks) {
                out.carriers.push_back(track.summary());
                track.publishPartial(out.reports);
            }
            nextPublish = now + .30;
        }
        input.erase(input.begin(), input.begin() + size / 2);
    }

    double rate;
    int size;
    double binHz;
    Fft wide, narrow, carrier;
    std::vector<IQ> input, fftData;
    std::vector<float> filter, average, peaks;
    std::array<float, narrowFft> taper{};
    std::vector<Track> tracks;
    std::int64_t block = 0, samples = 0;
    double nextScan = 0.0, nextPublish = 0.0;
};

int Report::validBytes() const {
    return int(std::count_if(payload.begin(), payload.end(), [](auto x) { return std::popcount(x) & 1; }));
}

std::string Report::text() const {
    std::string text;
    for (auto b : payload) {
        const char c = static_cast<char>(b & 0x7f);
        if (!(std::popcount(b) & 1)) text.push_back('?');
        else if (c == '\r' || c == '\n' || c == '\t' || (c >= 32 && c <= 126)) text.push_back(c);
        else text.push_back('.');
    }
    return text;
}

Decoder::Decoder() = default;
Decoder::~Decoder() = default;

void Decoder::reset(double sampleRate) {
    if (std::isfinite(sampleRate) && sampleRate >= 24000.0 && sampleRate <= 12000000.0)
        state_ = std::make_unique<State>(sampleRate);
    else
        state_.reset();
}

Update Decoder::process(std::span<const IQ> samples) {
    Update update;
    if (!state_) return update;
    auto& s = *state_;
    s.samples += std::int64_t(samples.size());
    update.seconds = double(s.samples) / s.rate;
    while (!samples.empty()) {
        const auto add = std::min(samples.size(), std::size_t(s.size) - s.input.size());
        s.input.insert(s.input.end(), samples.begin(), samples.begin() + add);
        samples = samples.subspan(add);
        if (s.input.size() == std::size_t(s.size)) s.work(update);
    }
    return update;
}

Update Decoder::finish() {
    Update update;
    if (!state_) return update;
    update.seconds = double(state_->samples) / state_->rate;
    update.carriersUpdated = true;
    for (auto& track : state_->tracks) {
        track.finish(state_->carrier, update.reports);
        update.carriers.push_back(track.summary());
    }
    state_.reset();
    return update;
}

} // namespace nadirstation::dcp
