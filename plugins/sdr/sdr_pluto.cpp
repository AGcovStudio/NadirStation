// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The PlutoSDR input, as a plugin.
//
// The driver itself is unchanged: this file only reports what it is and wraps it in the adapter.
#include "ReceiverAdapter.h"

#include <nadir/sdk/IReceiver.h>

#include <QObject>

namespace {

class PlutoReceiverPlugin final : public QObject, public nadir::sdk::IReceiverPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.receiver/1.0")
    Q_INTERFACES(nadir::sdk::IReceiverPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::ReceiverInfo> receivers() const override {
        return {{QStringLiteral("pluto"), NADIR_TEXT("PlutoSDR"),
             NADIR_TEXT("ADALM-PLUTO over IP or USB")}};
    }

    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id != QStringLiteral("pluto")) return nullptr;
        auto* adapter = new nadir::sdr::ReceiverAdapter<PlutoReceiver>(nadir::sdk::ReceiverRequest{});
        nadir::sdk::ReceiverCaps caps;
        caps.live = true; caps.network = true; caps.usb = true;
        caps.gain = true; caps.dcBlocking = true; caps.frequencyShift = true; caps.reportsSpectrum = true;
        adapter->describe(QStringLiteral("pluto"), QStringLiteral("PlutoSDR"), caps);
        return adapter;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }
};

}  // namespace

#include "sdr_pluto.moc"
