// FY-4C HRIT / FY-4B HRIT-II (DVB-S2) from a baseband file (6.0 MSym/s selects FY-4B): NadirStation_Fy4HritFile <file.cs16> <sample rate> <symbol rate> [out dir] [workers] [--live]
// cs16 = interleaved int16 I/Q. --live: decoder may drop frames when busy (as with a receiver);
// --drop: throw away one block of 262144 samples in 16 (a receiver overflow every 0.5 s at 8 MS/s).
// default: the front end waits for the decoder, so every frame is tried.
#include "../src/fy4hrit.h"
#include "../src/fy4bhrit.h"
#include <memory>
#include <QCoreApplication>
#include <QDir>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <thread>
namespace nadirstation::fy4hrit { QString ldpcStats(); }
namespace nadirstation::fy4bhrit { QString ldpcStats(); }
using namespace nadirstation;
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc < 4) { std::fprintf(stderr, "usage: %s file.cs16 fs rs [outdir] [workers] [--live]\n", argv[0]); return 1; }
    const double fs = std::atof(argv[2]), rs = std::atof(argv[3]);
    bool live = false, drop = false; int workers = 0; QString out = QDir::currentPath();
    for (int i = 4; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--live") live = true; else if (a == "--drop") drop = true; else if (i == 4) out = QString::fromLocal8Bit(argv[i]); else workers = std::atoi(argv[i]);
    }
    const bool b = std::fabs(rs - 6.0e6) < 50e3;
    std::unique_ptr<fy4hrit::IEngine> ep;
    if (b) ep = std::make_unique<fy4bhrit::Engine>(); else ep = std::make_unique<fy4hrit::Engine>();
    auto& e = *ep;
    e.setOutputRoot(out); e.setBlocking(!live); e.setWorkers(workers);
    if (!e.configure(fs, rs)) { std::fprintf(stderr, "bad rates\n"); return 1; }
    std::ifstream f(argv[1], std::ios::binary);
    std::vector<int16_t> raw(2 * 262144);
    std::vector<std::complex<float>> iq;
    uint64_t total = 0;
    const auto t0 = std::chrono::steady_clock::now();
    double feMs = 0;
    while (f.read(reinterpret_cast<char*>(raw.data()), std::streamsize(raw.size() * 2)) || f.gcount() > 0) {
        const size_t n = size_t(f.gcount()) / 4;
        static uint64_t readTotal = 0; readTotal += n;
        if (drop && (readTotal / 262144) % 16 == 15) continue;   // --drop: lose 262144 samples every ~0.5 s (receiver overflow)
        iq.resize(n);
        for (size_t i = 0; i < n; ++i) iq[i] = {raw[2 * i] / 2048.f, raw[2 * i + 1] / 2048.f};
        const auto a = std::chrono::steady_clock::now();
        e.process(iq);
        feMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
        total += n;
        if ((total / 262144) % 64 == 0) {
            auto u = e.takeLive();
            std::printf("[%6.2f s] lock %d metric %.2f off %.0f Hz | %s\n", total / fs, int(e.locked()), e.lockMeasure(), e.carrierOffsetHz(), e.summaryLine().toUtf8().constData());
            if (!u.message.isEmpty() && !u.message.contains(": frames ")) std::printf("   %s\n", u.message.toUtf8().constData());
            std::fflush(stdout);
        }
    }
    const double sig = total / fs;
    e.finish();
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%s\n", (b ? fy4bhrit::ldpcStats() : fy4hrit::ldpcStats()).toUtf8().constData());
    for (auto& u : e.takeCompleted()) std::printf("%s\n", u.message.toUtf8().constData());
    std::printf("signal %.2f s, wall %.2f s (%.2fx real time), front end %.2f s incl. waits; MODCOD/type 0x%02x\n", sig, wall, sig / wall, feMs / 1000, e.modcod());
    return 0;
}
