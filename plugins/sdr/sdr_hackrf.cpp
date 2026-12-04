// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The HackRF One input, as a plugin.
//
// The driver itself is unchanged: this file only reports what it is and wraps it in the adapter.
#include "DeviceFields.h"
#include "ReceiverAdapter.h"

#include <nadir/sdk/IReceiver.h>

#include <QObject>

namespace {

class HackRfReceiverPlugin final : public QObject, public nadir::sdk::IReceiverPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.receiver/1.0")
    Q_INTERFACES(nadir::sdk::IReceiverPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::ReceiverInfo> receivers() const override {
        nadir::sdk::ReceiverInfo info;
        info.id = QStringLiteral("hackrf");
        info.name = NADIR_TEXT("HackRF One");
        info.note = NADIR_TEXT("HackRF One, 8 MS/s, RF amplifier and LNA/VGA stages");
        info.caps = caps();
        info.order = 3;
        return {info};
    }

    // One gain figure is not enough for this radio: it splits the chain over an RF amplifier and
    // two variable stages, and which combination works is the operator's call. Declaring the three
    // separately is what keeps that knowledge in the driver instead of in the panel.
    QList<nadir::sdk::DeviceField> fields(const QString& id) const override {
        if (id != QStringLiteral("hackrf")) return {};
        using namespace nadir::sdr;
        nadir::sdk::DeviceField index = number("deviceIndex", NADIR_TEXT("Device index"), 0, 0, 15, 1);
        index.note = NADIR_TEXT("Position in libhackrf's device list, counting from 0.");
        const QStringList lna = numberedSteps(0, 40, 8);
        const QStringList vga = numberedSteps(0, 62, 2);
        QStringList lnaLabels, vgaLabels;
        for (const QString& v : lna) lnaLabels << QStringLiteral("%1 dB").arg(v);
        for (const QString& v : vga) vgaLabels << QStringLiteral("%1 dB").arg(v);
        return {
            index,
            flag("antennaPower", NADIR_TEXT("Antenna port power (3.3 V)"), false,
                 NADIR_TEXT("Powers an LNA through the antenna port. Leave off unless the LNA needs it.")),
            flag("amplifier", NADIR_TEXT("RF amplifier"), false,
                 NADIR_TEXT("The front-end amplifier. It adds gain and noise together; usually off below 1 GHz.")),
            choice("lna", NADIR_TEXT("LNA gain"), lna, lnaLabels, QStringLiteral("16"),
                   NADIR_TEXT("First variable stage, in 8 dB steps.")),
            choice("vga", NADIR_TEXT("VGA gain"), vga, vgaLabels, QStringLiteral("18"),
                   NADIR_TEXT("Baseband stage, in 2 dB steps.")),
        };
    }

    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id != QStringLiteral("hackrf")) return nullptr;
        auto* adapter = new nadir::sdr::ReceiverAdapter<HackRfReceiver>(nadir::sdk::ReceiverRequest{});
        adapter->describe(QStringLiteral("hackrf"), QStringLiteral("HackRF One"), caps());
        return adapter;
    }

private:
    static nadir::sdk::ReceiverCaps caps() {
        nadir::sdk::ReceiverCaps c;
        c.live = true; c.usb = true;
        c.gain = false;   // the three stages above are its gain control
        c.antennaPower = true; c.dcBlocking = true; c.frequencyShift = true; c.reportsSpectrum = true;
        c.maxSampleRate = 20e6;
        c.nativeFormat = QStringLiteral("cs16");
        return c;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }
};

}  // namespace

#include "sdr_hackrf.moc"
