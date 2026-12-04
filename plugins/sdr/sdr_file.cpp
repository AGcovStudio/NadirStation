// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The File input input, as a plugin.
//
// The driver itself is unchanged: this file only reports what it is and wraps it in the adapter.
#include "DeviceFields.h"
#include "ReceiverAdapter.h"

#include <nadir/sdk/IReceiver.h>

#include <QObject>

namespace {

class WavReceiverPlugin final : public QObject, public nadir::sdk::IReceiverPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.receiver/1.0")
    Q_INTERFACES(nadir::sdk::IReceiverPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::ReceiverInfo> receivers() const override {
        nadir::sdk::ReceiverInfo info;
        info.id = QStringLiteral("file");
        // The label is the one the Input list has always carried; the note names the formats,
        // since the label is the operator's landmark and is not the place to add one.
        info.name = NADIR_TEXT("File input (WAV / cs16 / cs8)");
        info.note = NADIR_TEXT("WAV or raw I/Q: cs16, cs8, cu8");
        info.caps = caps();
        info.order = 2;
        return {info};
    }

    // How a recording is played is the file driver's business, so the choices are declared here and
    // the values below are what applySettings(WavReceiver&) understands.
    QList<nadir::sdk::DeviceField> fields(const QString& id) const override {
        if (id != QStringLiteral("file")) return {};
        using namespace nadir::sdr;
        return {
            path("path", NADIR_TEXT("File"), QString(),
                 NADIR_TEXT("WAV: 2-channel 16-bit PCM, rate from the header. Raw I/Q: .cs16, .cs8, .cu8, "
                            "I and Q interleaved; the rate comes from a sidecar .txt, a number in the "
                            "name (2500000SPS), or the Sample rate box.")),
            choice("speed", NADIR_TEXT("Playback"),
                   {QStringLiteral("realtime"), QStringLiteral("4x"), QStringLiteral("max")},
                   {NADIR_TEXT("Real-time"), NADIR_TEXT("4×"), NADIR_TEXT("Offline contiguous (Max)")},
                   QStringLiteral("max"),
                   NADIR_TEXT("Real-time feeds the demodulator at the recorded rate; Max replays as fast as "
                              "the decoder accepts, which is how a recording is re-decoded in minutes.")),
            choice("fraction", NADIR_TEXT("Range"),
                   {QStringLiteral("1"), QStringLiteral("0.5"), QStringLiteral("0.25")},
                   {NADIR_TEXT("Full file"), NADIR_TEXT("First 50%"), NADIR_TEXT("First 25%")},
                   QStringLiteral("1")),
        };
    }

    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id != QStringLiteral("file")) return nullptr;
        auto* adapter = new nadir::sdr::ReceiverAdapter<WavReceiver>(nadir::sdk::ReceiverRequest{});
        adapter->describe(QStringLiteral("file"), QStringLiteral("File input"), caps());
        return adapter;
    }

private:
    static nadir::sdk::ReceiverCaps caps() {
        nadir::sdk::ReceiverCaps c;
        c.live = false; c.file = true; c.gain = false;
        c.dcBlocking = true; c.reportsSpectrum = true;
        c.adjustableSampleRate = false; c.adjustableBandwidth = false;
        return c;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }
};

}  // namespace

#include "sdr_file.moc"
