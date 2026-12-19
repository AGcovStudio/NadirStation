#include "ewaib.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <string_view>
#include <utility>

namespace nadirstation::ewaib {
namespace {
using Complex = std::complex<float>;
constexpr int alphabet = 512;
constexpr int symbolSamples = 2 * alphabet;
constexpr int fftSize = 4096;
constexpr int binScale = fftSize / symbolSamples;
constexpr int foldedBins = alphabet * binScale;
constexpr double sampleRate = 2.0 * bandwidthHz;
constexpr double tau = 2.0 * std::numbers::pi;

Complex multiply(Complex a, Complex b) {
    return {a.real() * b.real() - a.imag() * b.imag(),
            a.imag() * b.real() + a.real() * b.imag()};
}

double wrap(double value, double period) {
    value = std::fmod(value, period);
    return value < 0 ? value + period : value;
}

struct Peak {
    float height;
    double bin;
};

// Zero-padded dechirp FFT. Fold the two frequencies that represent the same CSS symbol.
class Correlator {
public:
    Correlator() {
        for (int i = 0; i < symbolSamples; ++i) {
            const double t = double(i) / symbolSamples;
            const double phase = tau * (alphabet / 2.0) * t * (1.0 - t);
            down_[i] = {float(std::cos(phase)), float(std::sin(phase))};
        }
        for (int i = 1; i < fftSize; ++i)
            reverse_[i] = (reverse_[i / 2] >> 1) | ((i & 1) * (fftSize / 2));
        for (int i = 0; i < fftSize / 2; ++i) {
            const double phase = -tau * i / fftSize;
            roots_[i] = {float(std::cos(phase)), float(std::sin(phase))};
        }
    }

    Peak find(const Complex* input, bool up = true) {
        // After bit reversal only every binScale-th input is nonzero. The first
        // log2(binScale) passes simply copy each value to its adjoining zeroes.
        for (int i = 0; i < symbolSamples; ++i)
            std::fill_n(bins_.data() + reverse_[i], binScale,
                        multiply(input[i], up ? down_[i] : std::conj(down_[i])));
        for (int width = 2 * binScale; width <= fftSize; width *= 2) {
            const int half = width / 2, step = fftSize / width;
            for (int base = 0; base < fftSize; base += width) {
                for (int j = 0; j < half; ++j) {
                    const auto even = bins_[base + j];
                    const auto odd = multiply(bins_[base + j + half], roots_[j * step]);
                    bins_[base + j] = even + odd;
                    bins_[base + j + half] = even - odd;
                }
            }
        }
        int best = 0;
        float height = 0;
        for (int i = 0; i < foldedBins; ++i) {
            const float power = std::norm(bins_[i]) + std::norm(bins_[i + foldedBins]);
            if (power > height) {
                best = i;
                height = power;
            }
        }
        const auto powerAt = [this](int i) {
            i = (i + foldedBins) % foldedBins;
            return std::norm(bins_[i]) + std::norm(bins_[i + foldedBins]);
        };
        const float left = powerAt(best - 1), right = powerAt(best + 1);
        const float curvature = left + right - 2 * height;
        const double fraction = curvature < 0 ? std::clamp(0.5 * (left - right) / curvature, -0.5, 0.5) : 0.0;
        return {height, wrap((best + fraction) / binScale, alphabet)};
    }

    float measure(const Complex* input, double frequencyBins, std::vector<Complex>& points) const {
        std::array<Complex, symbolSamples> mixed;
        Complex sum{};
        double received = 0;
        const double phase = -tau * frequencyBins / symbolSamples;
        const Complex step{float(std::cos(phase)), float(std::sin(phase))};
        Complex rotation{1, 0};
        for (int i = 0; i < symbolSamples; ++i) {
            mixed[i] = multiply(multiply(input[i], down_[i]), rotation);
            sum += mixed[i];
            received += std::norm(input[i]);
            rotation = multiply(rotation, step);
        }
        const auto average = sum / float(symbolSamples);
        const double total = received / symbolSamples;
        const double power = std::norm(average);
        const double noise = std::max(0.0, (total - power) * symbolSamples / (symbolSamples - 1));
        const double signal = std::max(0.0, power - noise / symbolSamples);
        points.clear();
        if (power > 0) {
            const auto scale = std::conj(average) / float(power);
            for (int i = 0; i < symbolSamples; i += 4)
                points.push_back(multiply(mixed[i], scale));
        }
        return signal > 0 && noise > 0 ? float(10 * std::log10(signal / noise))
                                       : std::numeric_limits<float>::quiet_NaN();
    }

private:
    std::array<Complex, symbolSamples> down_;
    std::array<Complex, fftSize> bins_;
    std::array<Complex, fftSize / 2> roots_;
    std::array<int, fftSize> reverse_{};
};

// Keep a fractional position and filter history across receiver blocks. The profile uses
// inverted I/Q, so conjugate while storing incoming samples.
class Resampler {
public:
    explicit Resampler(double rate) : step_(rate / sampleRate) {
        const double cutoff = std::min(0.46, 455000.0 / std::max(rate, minimumInputRate));
        for (int phase = 0; phase < phases; ++phase) {
            double sum = 0;
            for (int j = 0; j < taps; ++j) {
                const double offset = j - (taps / 2 - 1) - double(phase) / phases;
                const double x = tau * cutoff * offset;
                const double sinc = std::abs(x) < 1e-10 ? 2 * cutoff : 2 * cutoff * std::sin(x) / x;
                const double w = 0.5 + 0.5 * std::cos(tau * offset / taps);
                kernels_[phase][j] = float(sinc * w);
                sum += kernels_[phase][j];
            }
            for (auto& tap : kernels_[phase]) tap /= float(sum);
        }
    }

    void append(std::span<const Complex> samples, std::vector<Complex>& output) {
        if (!(step_ >= minimumInputRate / sampleRate)) return;
        input_.reserve(input_.size() + samples.size());
        for (const auto sample : samples) input_.push_back(std::conj(sample));
        while (position_ + taps / 2 < double(input_.size())) {
            const auto center = static_cast<std::size_t>(position_);
            const int phase = int((position_ - double(center)) * phases);
            const auto* start = input_.data() + center - (taps / 2 - 1);
            float i = 0, q = 0;
            for (int j = 0; j < taps; ++j) {
                i += start[j].real() * kernels_[phase][j];
                q += start[j].imag() * kernels_[phase][j];
            }
            output.emplace_back(i, q);
            position_ += step_;
        }
        const auto keepFrom = std::min(input_.size(), static_cast<std::size_t>(position_) - (taps / 2 - 1));
        input_.erase(input_.begin(), input_.begin() + static_cast<std::ptrdiff_t>(keepFrom));
        position_ -= double(keepFrom);
    }

private:
    static constexpr int taps = 24;
    static constexpr int phases = 64;
    double step_;
    double position_ = taps / 2 - 1;
    std::array<std::array<float, taps>, phases> kernels_{};
    std::vector<Complex> input_;
};

unsigned parity(unsigned v) { return std::popcount(v) & 1; }

std::array<std::uint8_t, 7> deinterleave(std::span<const unsigned> symbols) {
    std::array<std::uint8_t, 7> words{};
    for (unsigned i = 0; i < symbols.size(); ++i) {
        const auto binary = symbols[i] / 4;
        const auto gray = binary ^ (binary >> 1);
        const auto rotation = i % 7;
        const auto rotated = ((gray << rotation) | (gray >> (7 - rotation))) & 127;
        for (unsigned bit = 0; bit < 7; ++bit)
            words[bit] |= ((rotated >> bit) & 1) << i;
    }
    for (auto& word : words) {
        if (symbols.size() == 8) {
            const unsigned syndrome = parity(word & 0x4b) * 4 + parity(word & 0x17) * 2 + parity(word & 0x2e);
            constexpr std::array<unsigned, 8> corrections{0, 0, 0, 4, 0, 8, 1, 2};
            word ^= corrections[syndrome];
        }
        word &= 15;
    }
    return words;
}

bool checkHeader(const std::array<std::uint8_t, 7>& header) {
    if ((header[0] == 0 && header[1] == 0) || header[2] != 3) return false;
    const unsigned fields = (header[0] << 8) | (header[1] << 4) | header[2];
    constexpr std::array<unsigned, 5> masks{0xf00, 0x8e1, 0x49a, 0x257, 0x12f};
    unsigned checksum = 0;
    for (const auto mask : masks) checksum = (checksum << 1) | parity(fields & mask);
    return checksum == ((header[3] & 1) * 16u + header[4]);
}

bool checkPayload(std::span<std::uint8_t> bytes) {
    const auto length = bytes.size() - 2;
    unsigned whitening = 255;
    std::uint16_t crc = 0;
    for (std::size_t i = 0; i < length; ++i) {
        bytes[i] ^= whitening;
        whitening = ((whitening << 1) & 255) | parity(whitening & 0xb8);
        if (i + 2 >= length) continue;
        crc ^= std::uint16_t(bytes[i]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = std::uint16_t((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return bytes[length] == ((crc & 255) ^ bytes[length - 1]) &&
           bytes[length + 1] == ((crc >> 8) ^ (length > 1 ? bytes[length - 2] : 0));
}

struct Sync {
    std::size_t start = 0;
    double reference = 0;
    double offset = 0;
};

std::uint32_t bigEndian(const std::uint8_t* p, unsigned size) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < size; ++i) value = (value << 8) | p[i];
    return value;
}

std::uint32_t fileCrc(std::span<const std::uint8_t> bytes) {
    std::uint32_t crc = 0xffffffffu;
    for (const auto byte : bytes) {
        crc ^= byte;
        for (int i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return crc ^ 0xffffffffu;
}

bool safeName(std::string_view name) {
    return !name.empty() && name.front() != '.' && name.back() != '.' &&
           std::all_of(name.begin(), name.end(), [](unsigned char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
           });
}

class Files {
public:
    void feed(Packet& packet, std::vector<File>& ready) {
        const auto* bytes = packet.bytes.data();
        if (packet.bytes.size() < 4 || bytes[0] != 'S' || bytes[1] != 'W') return;
        packet.fileId = bytes[3];
        switch (bytes[2]) {
        case 1:
            if (packet.bytes.size() < 15 || packet.bytes[4] + 15u > packet.bytes.size()) break;
            packet.kind = PacketKind::Header;
            start(bytes, packet);
            break;
        case 2:
            if (packet.bytes.size() != 255) break;
            packet.kind = PacketKind::Data;
            packet.block = bigEndian(bytes + 4, 2);
            if (active_ && active_->file.fileId == packet.fileId &&
                packet.block < active_->file.blocks && bigEndian(bytes + 6, 2) == blockBytes) {
                const auto offset = packet.block * blockBytes;
                auto& data = active_->file.bytes;
                std::copy_n(bytes + 8, std::min(blockBytes, data.size() - offset), data.begin() + offset);
                active_->received[packet.block] = true;
            }
            break;
        case 3:
            if (packet.bytes.size() != 10) break;
            packet.kind = PacketKind::End;
            packet.block = bigEndian(bytes + 4, 2);
            packet.fileChecksum = bigEndian(bytes + 6, 4);
            close(packet, ready);
            break;
        default:
            break;
        }
    }

    void finish() {
        if (!active_) return;
        ++failed;
        active_.reset();
    }

    std::uint64_t completed = 0, failed = 0;

private:
    static constexpr std::size_t blockBytes = 247;
    struct Transfer {
        File file;
        std::vector<bool> received;
    };

    void start(const std::uint8_t* bytes, Packet& packet) {
        const auto sizeOfName = bytes[4];
        if (!sizeOfName || sizeOfName > 120) return;
        const std::string name(reinterpret_cast<const char*>(bytes + 5), sizeOfName);
        const auto* meta = bytes + 5 + sizeOfName;
        const auto size = bigEndian(meta, 4);
        const auto checksum = bigEndian(meta + 4, 4);
        const auto blocks = bigEndian(meta + 8, 2);
        if (!safeName(name) || !size || size > 1024 * 1024 || blocks != (size + blockBytes - 1) / blockBytes) return;
        packet.fileName = name;
        packet.fileSize = size;
        packet.fileChecksum = checksum;
        packet.block = blocks;
        if (active_ && active_->file.name == name && active_->file.fileId == packet.fileId &&
            active_->file.checksum == checksum && active_->file.bytes.size() == size) return;
        finish();
        active_.emplace();
        active_->file.name = name;
        active_->file.fileId = packet.fileId;
        active_->file.checksum = checksum;
        active_->file.blocks = blocks;
        active_->file.bytes.resize(size);
        active_->received.resize(blocks);
    }

    void close(const Packet& packet, std::vector<File>& ready) {
        if (!active_ || active_->file.fileId != packet.fileId) return;
        const auto& file = active_->file;
        if (file.blocks == packet.block && file.checksum == packet.fileChecksum &&
            std::all_of(active_->received.begin(), active_->received.end(), [](bool have) { return have; }) &&
            fileCrc(file.bytes) == packet.fileChecksum) {
            ++completed;
            active_->file.seconds = packet.seconds;
            ready.push_back(std::move(active_->file));
            active_.reset();
        } else {
            finish();
        }
    }

    std::optional<Transfer> active_;
};

std::optional<Sync> synchronize(Correlator& fft, const Complex* iq, std::size_t cursor, double coarse) {
    auto pos = std::ptrdiff_t(cursor) - std::lround(2.0 * coarse);
    for (int i = 0; i < 8; ++i, pos += symbolSamples) {
        const auto up = fft.find(iq + pos);
        const auto down = fft.find(iq + pos, false);
        if (down.height <= up.height) continue;
        pos += symbolSamples;
        const auto nextDown = fft.find(iq + pos, false);
        pos += std::lround(std::remainder(nextDown.bin, alphabet));
        if (pos < 4 * symbolSamples) return {};
        const auto reference = fft.find(iq + pos - 4 * symbolSamples).bin;
        const double offset = std::remainder(reference, alphabet) * symbolRate;
        const auto beforeUp = fft.find(iq + pos - symbolSamples);
        const auto beforeDown = fft.find(iq + pos - symbolSamples, false);
        pos += (beforeUp.height > beforeDown.height ? 9 : 5) * symbolSamples / 4;
        const auto first = fft.find(iq + pos - 17 * symbolSamples / 4).bin;
        const auto second = fft.find(iq + pos - 13 * symbolSamples / 4).bin;
        if (std::abs(std::remainder(first - reference - 8, alphabet)) > 2.0 ||
            std::abs(std::remainder(second - reference - 16, alphabet)) > 2.0)
            return {};
        return Sync{std::size_t(pos), reference, offset};
    }
    return {};
}
} // namespace

struct Decoder::State {
    explicit State(double rate) : resampler(rate) {}

    unsigned symbol(std::size_t index) {
        const auto peak = fft.find(iq.data() + locked->start + index * symbolSamples);
        const double raw = std::round(peak.bin - locked->reference) -
                           (index + 2) * alphabet * locked->offset / centerHz;
        const double delta = wrap(raw - lastRaw, 4.0);
        timingDrift -= delta >= 2 ? delta - 4.0 : delta;
        lastRaw = raw;
        return unsigned(std::lround(wrap(raw + timingDrift, alphabet))) % alphabet;
    }

    Update drain() {
        Update result;
        while (cursor + symbolSamples <= iq.size()) {
            if (!locked) {
                if (repeat >= 5) {
                    if (cursor + 14 * symbolSamples > iq.size()) break;
                    locked = synchronize(fft, iq.data(), cursor, lastBin);
                    repeat = 0;
                    if (!locked) continue;
                    headerReady = false;
                    lastRaw = 1.0;
                    timingDrift = 0.0;
                } else {
                    const auto peak = fft.find(iq.data() + cursor);
                    repeat = std::abs(std::remainder(peak.bin - lastBin, alphabet)) <= 1.1 ? repeat + 1 : 1;
                    lastBin = peak.bin;
                    cursor += symbolSamples;
                    continue;
                }
            }
            if (!headerReady) {
                if (locked->start + 8 * symbolSamples > iq.size()) break;
                std::array<unsigned, 8> syms;
                for (std::size_t i = 0; i < syms.size(); ++i) syms[i] = symbol(i);
                header = deinterleave(syms);
                if (!checkHeader(header)) {
                    cursor = locked->start + 7 * symbolSamples;
                    locked.reset();
                    continue;
                }
                ++phyHeaders;
                headerReady = true;
                payloadLength = (header[0] << 4) | header[1];
                const auto preamble = locked->start - 21 * symbolSamples / 4;
                const auto preamblePeak = fft.find(iq.data() + preamble).bin;
                snr = fft.measure(iq.data() + preamble, std::remainder(preamblePeak, alphabet), points);
                offsetHz = -locked->offset;
                lastHeaderTime = double(base + locked->start) / sampleRate;
            }
            // The PHY header carries two payload nibbles. Each group of five
            // data chirps then carries seven nibbles, including two CRC bytes.
            const auto symbolCount = 8 + 5 * ((2 * (payloadLength + 2) - 2 + 6) / 7);
            const auto end = locked->start + symbolCount * symbolSamples;
            if (end > iq.size()) break;
            std::array<std::uint8_t, 520> nibbles{};
            nibbles[0] = header[5];
            nibbles[1] = header[6];
            unsigned n = 2;
            for (std::size_t first = 8; first < symbolCount; first += 5) {
                std::array<unsigned, 5> syms;
                for (std::size_t i = 0; i < syms.size(); ++i) syms[i] = symbol(first + i);
                const auto part = deinterleave(syms);
                for (const auto value : part) nibbles[n++] = value;
            }
            std::array<std::uint8_t, 257> bytes;
            for (std::size_t i = 0; i < payloadLength + 2; ++i)
                bytes[i] = nibbles[2 * i] | (nibbles[2 * i + 1] << 4);
            if (checkPayload(std::span(bytes).first(payloadLength + 2))) {
                ++goodPackets;
                Packet packet;
                packet.seconds = lastHeaderTime;
                packet.carrierOffsetHz = offsetHz;
                packet.snr = snr;
                packet.bytes.assign(bytes.begin(), bytes.begin() + std::ptrdiff_t(payloadLength));
                result.packets.push_back(std::move(packet));
            } else {
                ++badCrc;
            }
            cursor = end;
            locked.reset();
        }
        for (auto& packet : result.packets) files.feed(packet, result.files);
        result.completeFiles = files.completed;
        result.badFiles = files.failed;
        result.seconds = double(base + iq.size()) / sampleRate;
        result.phyHeaders = phyHeaders;
        result.goodPackets = goodPackets;
        result.badCrc = badCrc;
        result.carrier = phyHeaders > 0 && result.seconds - lastHeaderTime < 1.25;
        if (result.carrier) {
            result.snr = snr;
            result.carrierOffsetHz = offsetHz;
            result.points = points;
        }
        const auto retainedFrom = locked ? std::min(cursor, locked->start - 6 * symbolSamples) : cursor;
        const auto prefix = retainedFrom > 12 * symbolSamples ? retainedFrom - 12 * symbolSamples : 0;
        if (prefix >= 32 * symbolSamples) {
            iq.erase(iq.begin(), iq.begin() + static_cast<std::ptrdiff_t>(prefix));
            cursor -= prefix;
            if (locked) locked->start -= prefix;
            base += prefix;
        }
        return result;
    }

    Resampler resampler;
    Correlator fft;
    Files files;
    std::vector<Complex> iq, points;
    std::optional<Sync> locked;
    std::uint64_t base = 0, phyHeaders = 0, goodPackets = 0, badCrc = 0;
    std::size_t cursor = 4 * symbolSamples;
    int repeat = 0;
    double lastBin = 0, lastRaw = 1, timingDrift = 0, lastHeaderTime = 0, offsetHz = 0;
    float snr = 0;
    bool headerReady = false;
    std::size_t payloadLength = 0;
    std::array<std::uint8_t, 7> header{};
};

Decoder::Decoder() = default;
Decoder::~Decoder() = default;

void Decoder::reset(double rate) { state_ = std::make_unique<State>(rate); }

Update Decoder::process(std::span<const std::complex<float>> samples) {
    if (!state_) return {};
    state_->resampler.append(samples, state_->iq);
    return state_->drain();
}

Update Decoder::finish() {
    if (!state_) return {};
    auto result = state_->drain();
    state_->files.finish();
    result.badFiles = state_->files.failed;
    result.carrier = false;
    return result;
}

Product inspectProduct(const File& file) {
    Product result;
    const std::string_view name(file.name);
    const auto& bytes = file.bytes;
    constexpr std::string_view signature = "NCSW";
    const auto marker = std::search(bytes.begin(), bytes.end(), signature.begin(), signature.end());
    const std::size_t prefix = std::distance(bytes.begin(), marker);
    const auto dateFromName = name.rfind('_');
    if (dateFromName != name.npos && name.size() >= dateFromName + 15) {
        const auto timestamp = name.substr(dateFromName + 1, 14);
        if (std::all_of(timestamp.begin(), timestamp.end(), [](char c) { return c >= '0' && c <= '9'; }))
            result.timestamp = timestamp;
    }

    if (name.ends_with(".txt")) {
        result.kind = ProductKind::Text;
        result.type = "Text";
        return result;
    }
    if (marker == bytes.end() || prefix < 2 || prefix > 8 || bytes.size() < prefix + 10 ||
        bytes[bytes.size() - 2] != '=' || bytes.back() != '=')
        return result;
    const std::string_view label(reinterpret_cast<const char*>(bytes.data()), prefix);
    const auto* body = bytes.data() + prefix + 10;
    const auto* end = bytes.data() + bytes.size() - 2;
    if (body > end) return result;
    if (label.ends_with("_CHN") || label.ends_with("_GLB")) {
        const bool china = label.ends_with("_CHN");
        const auto type = label.substr(0, label.size() - 4);
        if (type == "foF2") result.type = "foF2 · F2 critical frequency";
        else if (type == "hmF2") result.type = "hmF2 · F2 peak height";
        else if (type == "TEC") result.type = "TEC · Total electron content";
        else return result;
        const unsigned columns = china ? 71 : 73;
        const unsigned rows = china ? 61 : 71;
        const unsigned width = type == "foF2" ? 2 : 1;
        if (end - body != columns * rows * width) return result;
        result.kind = ProductKind::Grid;
        result.region = china ? "China" : "Global";
        result.columns = columns;
        result.rows = rows;
        result.values.reserve(columns * rows);
        for (auto* p = body; p != end; p += width) result.values.push_back(bigEndian(p, width));
    } else if (label == "Index" && end - body == 16) {
        result.kind = ProductKind::DailyIndex;
        result.type = "Daily index";
        // The index embeds a YYYYMMDD date. The first of its nine values starts
        // two bytes before the end of the longer grid timestamp field.
        for (auto* p = body - 2; p != end; p += 2) result.values.push_back(bigEndian(p, 2));
    } else if (name.find("_WARN_") != name.npos && (end - body == 3 || end - body == 4)) {
        result.kind = ProductKind::Notice;
        result.type = "Space weather notice · " + std::string(label);
        for (auto* p = body; p != end; ++p) result.values.push_back(*p);
    }
    return result;
}

} // namespace nadirstation::ewaib
