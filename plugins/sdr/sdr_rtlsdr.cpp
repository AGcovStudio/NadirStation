// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The RTL-SDR input, as a plugin.
//
// The driver itself is unchanged: this file only reports what it is and wraps it in the adapter.
#include "DeviceFields.h"
#include "ReceiverAdapter.h"

#include <nadir/sdk/IReceiver.h>

#include <QObject>

namespace {

class RtlSdrReceiverPlugin final : public QObject, public nadir::sdk::IReceiverPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.receiver/1.0")
    Q_INTERFACES(nadir::sdk::IReceiverPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::ReceiverInfo> receivers() const override {
        nadir::sdk::ReceiverInfo info;
        info.id = QStringLiteral("rtlsdr");
        info.name = NADIR_TEXT("RTL-SDR");
        info.note = NADIR_TEXT("RTL2832U dongles, 2.4-3.2 MS/s");
        info.caps = caps();
        info.order = 1;
        return {info};
    }

    QList<nadir::sdk::DeviceField> fields(const QString& id) const override {
        if (id != QStringLiteral("rtlsdr")) return {};
        using namespace nadir::sdr;
        nadir::sdk::DeviceField index = number("deviceIndex", NADIR_TEXT("Device index"), 0, 0, 31, 1);
        index.note = NADIR_TEXT("Position in the driver's device list, counting from 0.");
        return {
            index,
            flag("biasTee", NADIR_TEXT("Bias-T power"), false,
                 NADIR_TEXT("Powers a downlink LNA through the antenna cable. Leave off unless the "
                            "LNA needs it: on a dongle without one it is a short across the input.")),
        };
    }

    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id != QStringLiteral("rtlsdr")) return nullptr;
        auto* adapter = new nadir::sdr::ReceiverAdapter<RtlSdrReceiver>(nadir::sdk::ReceiverRequest{});
        adapter->describe(QStringLiteral("rtlsdr"), QStringLiteral("RTL-SDR"), caps());
        return adapter;
    }

private:
    static nadir::sdk::ReceiverCaps caps() {
        nadir::sdk::ReceiverCaps c;
        c.live = true; c.usb = true;
        c.gain = true; c.biasTee = true; c.dcBlocking = true; c.frequencyShift = true; c.reportsSpectrum = true;
        c.maxSampleRate = 3.2e6;
        c.nativeFormat = QStringLiteral("cu8");
        return c;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }
};

}  // namespace

#include "sdr_rtlsdr.moc"
