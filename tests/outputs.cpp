// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The output stages, and every chain shipped in pipelines/.
//
// Two things are checked here that a build cannot check:
//
//  * an output stage writes what it says it writes -- a packed bit file, a text product with one
//    header, a WAV whose sizes are patched at the end, an xRIT image expanded to a PNG;
//  * every chain in pipelines/ builds against the plugins actually present. A chain file is data,
//    so a renamed stage or a typo in an id would otherwise only be found by an operator selecting
//    that chain at night.
//
// The xRIT sample is generated in the test: an uncompressed 4x2, 8-bit image with a primary header
// and one image-structure record. That is the smallest file the format allows, and it exercises the
// same splitter and expander a real reception goes through.

#include <nadir/core/I18n.h>
#include <nadir/core/JsonPipeline.h>
#include <nadir/core/PluginRegistry.h>
#include <nadir/sdk/IDspStage.h>
#include <nadir/sdk/IHost.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QStringList>
#include <QTemporaryDir>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

class TestHost final : public nadir::sdk::IHost {
public:
    explicit TestHost(QString root) : root_(std::move(root)) {}

    void status(nadir::sdk::Level level, const QString& text) override {
        if (level == nadir::sdk::Level::Error) {
            ++errors;
            std::printf("      error: %s\n", qUtf8Printable(text));
        }
    }
    void log(const QString& text) override { std::printf("      log: %s\n", qUtf8Printable(text)); }
    QString outputRoot() const override { return root_; }
    QString sessionDirectory() override {
        const QString dir = QDir(root_).filePath(QStringLiteral("session"));
        QDir().mkpath(dir);
        return dir;
    }
    void constellation(const nadir::sdk::SampleBlockPtr&) override {}
    void statistics(int, int, int, float, float) override {}
    void imagePreview(const QString&, const QStringList&) override {}
    void images(const QString&, const QStringList& paths) override { images_ += paths; }
    void liveImage(const QString&, const QImage&, const QString&) override {}
    bool exportFrames() const override { return false; }
    void archiveFrame(const QString&, const QByteArray&) override {}
    void event(const QString&, const QVariant&) override {}
    void diagnostics(const QVariant&) override {}
    QString satelliteName() const override { return QStringLiteral("TEST"); }
    QString gk2aKeyPath() const override { return {}; }
    bool frameExportEnabled() const override { return false; }

    int errors = 0;
    QStringList images_;

private:
    QString root_;
};

nadir::sdk::Buffer bytesOf(std::initializer_list<std::uint8_t> values) {
    nadir::sdk::Buffer b;
    b.kind = nadir::sdk::Buffer::Kind::Bytes;
    b.bytes.assign(values.begin(), values.end());
    return b;
}

QByteArray readAll(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

// A whole xRIT file: primary header, one image-structure record, an uncompressed data field.
std::vector<std::uint8_t> makeXrit(int width, int height, int bits) {
    std::vector<std::uint8_t> file;
    const std::size_t dataBytes = std::size_t(width) * std::size_t(height) * std::size_t(bits) / 8;
    const std::uint32_t headerLength = 16 + 9;
    const std::uint64_t dataBits = std::uint64_t(dataBytes) * 8;
    auto put16 = [&file](std::uint16_t v) { file.push_back(std::uint8_t(v >> 8)); file.push_back(std::uint8_t(v & 0xff)); };
    auto put32 = [&file](std::uint32_t v) {
        for (int i = 3; i >= 0; --i) file.push_back(std::uint8_t((v >> (8 * i)) & 0xff));
    };
    // Primary header: type 0, length 16, file type 0 (image), header length, data length.
    file.push_back(0);
    put16(16);
    file.push_back(0);
    put32(headerLength);
    for (int i = 7; i >= 0; --i) file.push_back(std::uint8_t((dataBits >> (8 * i)) & 0xff));
    // Image structure record (type 1): nb, nc, nl, compression 0 (none).
    file.push_back(1);
    put16(9);
    file.push_back(std::uint8_t(bits));
    put16(std::uint16_t(width));
    put16(std::uint16_t(height));
    file.push_back(0);
    for (std::size_t i = 0; i < dataBytes; ++i) file.push_back(std::uint8_t(i * 16));
    return file;
}

void testBytesAndText(TestHost& host) {
    auto& registry = nadir::PluginRegistry::instance();
    {
        auto file = registry.createStage(QStringLiteral("output.file"));
        check(bool(file), "output.file is available");
        if (file) {
            file->attach(&host);
            check(file->configure({{QStringLiteral("name"), QStringLiteral("raw")},
                                   {QStringLiteral("extension"), QStringLiteral("bin")}}),
                  "output.file configures");
            nadir::sdk::Buffer in = bytesOf({1, 2, 3, 4});
            nadir::sdk::Buffer out;
            check(file->process(in, out) && out.kind == nadir::sdk::Buffer::Kind::None,
                  "output.file consumes and produces nothing");
            file->finish();
            const QString path = QDir(host.sessionDirectory()).filePath(QStringLiteral("output/raw_00001.bin"));
            check(readAll(path) == QByteArray("\x01\x02\x03\x04", 4), "output.file wrote the bytes");
        }
    }
    {
        auto text = registry.createStage(QStringLiteral("output.text"));
        check(bool(text), "output.text is available");
        if (text) {
            text->attach(&host);
            check(text->configure({{QStringLiteral("name"), QStringLiteral("rows")},
                                   {QStringLiteral("header"), QStringLiteral("a,b")}}),
                  "output.text configures");
            nadir::sdk::Buffer out;
            nadir::sdk::Buffer first = bytesOf({'1', ',', '2'});
            nadir::sdk::Buffer second = bytesOf({'3', ',', '4'});
            text->process(first, out);
            text->process(second, out);
            text->finish();
            const QString path = QDir(host.sessionDirectory()).filePath(QStringLiteral("output/rows.txt"));
            const QByteArray got = readAll(path);
            if (got != QByteArray("a,b\n1,2\n3,4\n"))
                std::printf("      got: %s\n", got.toHex(' ').constData());
            check(got == QByteArray("a,b\n1,2\n3,4\n"), "output.text: one header, one line per block");
        }
    }
    {
        auto bits = registry.createStage(QStringLiteral("output.bits"));
        check(bool(bits), "output.bits is available");
        if (bits) {
            bits->attach(&host);
            bits->configure({{QStringLiteral("name"), QStringLiteral("packed")},
                             {QStringLiteral("bitOrder"), QStringLiteral("msb")}});
            nadir::sdk::Buffer in;
            in.kind = nadir::sdk::Buffer::Kind::Bits;
            in.bytes = {1, 0, 1, 0, 1, 0, 1, 0};
            nadir::sdk::Buffer out;
            bits->process(in, out);
            bits->finish();
            const QString path = QDir(host.sessionDirectory()).filePath(QStringLiteral("output/packed_00001.bin"));
            check(readAll(path) == QByteArray("\xAA", 1), "output.bits packs MSB first");
        }
    }
}

void testWav(TestHost& host) {
    auto& registry = nadir::PluginRegistry::instance();
    auto wav = registry.createStage(QStringLiteral("output.iq.wav"));
    check(bool(wav), "output.iq.wav is available");
    if (!wav) return;
    wav->attach(&host);
    check(wav->configure({{QStringLiteral("name"), QStringLiteral("capture")},
                          {QStringLiteral("sampleRate"), 48000}}),
          "output.iq.wav configures");
    nadir::sdk::Buffer in;
    in.kind = nadir::sdk::Buffer::Kind::Iq;
    in.iq = {{0.5f, -0.5f}, {1.0f, -1.0f}, {0.0f, 0.25f}, {-0.25f, 0.0f}};
    nadir::sdk::Buffer out;
    wav->process(in, out);
    wav->finish();
    const QString path = QDir(host.sessionDirectory()).filePath(QStringLiteral("output/capture.wav"));
    const QByteArray data = readAll(path);
    check(data.size() == 44 + 4 * 4, "output.iq.wav: header plus four stereo frames");
    check(data.startsWith("RIFF") && data.mid(8, 4) == "WAVE", "output.iq.wav: RIFF/WAVE");
    const auto read32 = [&data](int at) {
        return std::uint32_t(std::uint8_t(data[at])) | (std::uint32_t(std::uint8_t(data[at + 1])) << 8)
               | (std::uint32_t(std::uint8_t(data[at + 2])) << 16) | (std::uint32_t(std::uint8_t(data[at + 3])) << 24);
    };
    check(read32(4) == std::uint32_t(36 + 16), "output.iq.wav: RIFF size patched");
    check(read32(24) == 48000u, "output.iq.wav: sample rate in the header");
    check(read32(40) == 16u, "output.iq.wav: data size patched");
}

void testXrit(TestHost& host) {
    auto& registry = nadir::PluginRegistry::instance();
    auto stage = registry.createStage(QStringLiteral("output.xrit.image"));
    check(bool(stage), "output.xrit.image is available");
    if (!stage) return;
    stage->attach(&host);
    check(stage->configure({{QStringLiteral("name"), QStringLiteral("test")}}),
          "output.xrit.image configures");
    const auto file = makeXrit(4, 2, 8);
    // Two blocks, cut in the middle of the file: the stage must hold the tail and finish it.
    nadir::sdk::Buffer in;
    in.kind = nadir::sdk::Buffer::Kind::Bytes;
    in.bytes.assign(file.begin(), file.begin() + 10);
    nadir::sdk::Buffer out;
    stage->process(in, out);
    in.bytes.assign(file.begin() + 10, file.end());
    stage->process(in, out);
    stage->finish();
    const auto images = QDir(QDir(host.sessionDirectory()).filePath(QStringLiteral("output")))
                            .entryList({QStringLiteral("test_*_ch00*.png")}, QDir::Files);
    check(!images.isEmpty(), "output.xrit.image wrote a PNG from a split stream");
    check(!host.images_.isEmpty(), "output.xrit.image handed the picture to the image list");
    const QImage image(QDir(QDir(host.sessionDirectory()).filePath(QStringLiteral("output"))).filePath(images.value(0)));
    check(image.width() == 4 && image.height() == 2, "output.xrit.image: the picture is 4x2");
}

// Every shipped chain must build against the plugins that are installed. The bench chain is a
// chain too; the point is that no file in pipelines/ is allowed to rot.
void testShippedChains(TestHost& host) {
    const QString dir = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("pipelines"));
    QStringList errors;
    const auto specs = nadir::loadJsonPipelines(dir, &errors);
    check(!specs.isEmpty(), "pipelines/ holds at least one chain");
    for (const auto& error : errors) std::printf("      %s\n", qUtf8Printable(error));
    check(errors.isEmpty(), "every chain file parses");
    for (const auto& spec : specs) {
        const int before = host.errors;
        nadir::JsonPipeline pipeline(spec);
        pipeline.configure(&host, nadir::sdk::SessionConfig{});
        const bool ok = host.errors == before;
        std::printf("%s  chain %s builds (%lld stages)\n", ok ? "ok  " : "FAIL", qUtf8Printable(spec.id),
                    static_cast<long long>(spec.stages.size()));
        if (!ok) ++failures;
    }
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir work;
    if (!work.isValid()) {
        std::printf("cannot create a temporary directory\n");
        return 2;
    }
    auto& registry = nadir::PluginRegistry::instance();
    registry.setSearchPaths({QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins"))});
    registry.scan();
    if (registry.stages().isEmpty()) {
        std::printf("no stages loaded; the plugins are missing\n");
        return 2;
    }

    TestHost host(work.path());
    testBytesAndText(host);
    testWav(host);
    testXrit(host);
    testShippedChains(host);

    std::printf("%s (%d failures)\n", failures == 0 ? "all checks passed" : "checks failed", failures);
    return failures == 0 ? 0 : 1;
}
