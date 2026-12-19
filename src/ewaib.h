#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace nadirstation::ewaib {

inline constexpr double centerHz = 1697000000.0;
inline constexpr double bandwidthHz = 812500.0;
inline constexpr double minimumInputRate = 1000000.0;
inline constexpr double symbolRate = bandwidthHz / 512.0;

enum class PacketKind : std::uint8_t { Other, Header, Data, End };

struct Packet {
    double seconds = 0.0;
    double carrierOffsetHz = 0.0;
    float snr = 0.0f;
    PacketKind kind = PacketKind::Other;
    unsigned fileId = 0;
    unsigned block = 0;
    std::uint32_t fileSize = 0;
    std::uint32_t fileChecksum = 0;
    std::string fileName;
    std::vector<std::uint8_t> bytes;
};

struct File {
    std::string name;
    unsigned fileId = 0;
    unsigned blocks = 0;
    std::uint32_t checksum = 0;
    unsigned receptions = 1;
    double seconds = 0.0;
    std::vector<std::uint8_t> bytes;
};

enum class ProductKind { Binary, Grid, DailyIndex, Notice, Text };

struct Product {
    ProductKind kind = ProductKind::Binary;
    std::string type;
    std::string region;
    std::string timestamp;
    unsigned columns = 0;
    unsigned rows = 0;
    std::vector<unsigned> values;
};

Product inspectProduct(const File& file);

struct Update {
    double seconds = 0.0;
    std::uint64_t phyHeaders = 0;
    std::uint64_t goodPackets = 0;
    std::uint64_t badCrc = 0;
    std::uint64_t completeFiles = 0;
    std::uint64_t badFiles = 0;
    bool carrier = false;
    double carrierOffsetHz = 0.0;
    float snr = 0.0f;
    std::string archivePath;
    std::vector<std::complex<float>> points;
    std::vector<Packet> packets;
    std::vector<File> files;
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

} // namespace nadirstation::ewaib
