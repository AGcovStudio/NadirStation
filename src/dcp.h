#pragma once

#include <complex>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace nadirstation::dcp {

struct Carrier {
    double offsetHz = 0.0;
    float cn = 0.0f;
    float ebn0 = 0.0f;
    bool synchronized = false;
    std::vector<std::complex<float>> points;
};

struct Report {
    std::uint32_t address = 0;
    std::uint32_t addressWord = 0;
    double syncSeconds = 0.0;
    double offsetHz = 0.0;
    float cn = 0.0f;
    float ebn0 = 0.0f;
    bool final = false;
    bool endMarker = false;
    std::vector<std::uint8_t> payload;

    int validBytes() const;
    std::string text() const;
};

struct Update {
    double seconds = 0.0;
    bool carriersUpdated = false;
    std::vector<Carrier> carriers;
    std::vector<Report> reports;
};

class Decoder {
public:
    Decoder();
    ~Decoder();
    void reset(double sampleRate);
    Update process(std::span<const std::complex<float>> samples);
    Update finish();

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace nadirstation::dcp
