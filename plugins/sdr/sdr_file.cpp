// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The File input input, as a plugin.
//
// The driver itself is unchanged: this file only reports what it is and wraps it in the adapter.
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
        return {{QStringLiteral("file"), NADIR_TEXT("File input"),
             NADIR_TEXT("WAV or raw I/Q recording (cs16, cs8, cu8)")}};
    }

    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id != QStringLiteral("file")) return nullptr;
        auto* adapter = new nadir::sdr::ReceiverAdapter<WavReceiver>(nadir::sdk::ReceiverRequest{});
        nadir::sdk::ReceiverCaps caps;
        caps.live = false; caps.file = true; caps.gain = false;
        caps.dcBlocking = true; caps.reportsSpectrum = true; caps.adjustableSampleRate = false;
        adapter->describe(QStringLiteral("file"), QStringLiteral("File input"), caps);
        return adapter;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }
};

}  // namespace

#include "sdr_file.moc"
