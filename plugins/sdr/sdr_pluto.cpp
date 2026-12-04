// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The PlutoSDR input, as a plugin.
//
// The driver itself is unchanged: this file only reports what it is and wraps it in the adapter.
// Two entries, one board: the network and the USB backend differ in what they need from the
// operator (an address against a serial), and the Input list has always shown them separately.
// The entry decides which backend, so no control is added to the panel for it.
#include "ReceiverAdapter.h"

#include <nadir/sdk/IReceiver.h>

#include <QObject>

namespace {

nadir::sdk::ReceiverCaps plutoCaps() {
    nadir::sdk::ReceiverCaps c;
    c.live = true; c.network = true; c.usb = true;
    c.gain = true; c.dcBlocking = true; c.frequencyShift = true; c.reportsSpectrum = true;
    c.maxSampleRate = 61.44e6;
    c.nativeFormat = QStringLiteral("cs16");
    return c;
}

// The USB entry is the same driver with one field decided by the list entry instead of by a
// control: the operator already chose it. Forcing it here keeps the host from having to know that
// the two entries are one board.
class PlutoUsbAdapter final : public nadir::sdr::ReceiverAdapter<PlutoReceiver> {
public:
    PlutoUsbAdapter() : nadir::sdr::ReceiverAdapter<PlutoReceiver>(nadir::sdk::ReceiverRequest{}) {}
    bool open(const nadir::sdk::ReceiverRequest& request) override {
        nadir::sdk::ReceiverRequest usb = request;
        usb.usb = true;
        return nadir::sdr::ReceiverAdapter<PlutoReceiver>::open(usb);
    }
};

class PlutoReceiverPlugin final : public QObject, public nadir::sdk::IReceiverPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.receiver/1.0")
    Q_INTERFACES(nadir::sdk::IReceiverPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::ReceiverInfo> receivers() const override {
        using namespace nadir::sdk;
        ReceiverInfo ip;
        ip.id = QStringLiteral("pluto");
        ip.name = NADIR_TEXT("Pluto IP");
        ip.note = NADIR_TEXT("ADALM-PLUTO over the network");
        ip.caps = plutoCaps();
        ip.order = 0;
        ReceiverInfo usb;
        usb.id = QStringLiteral("pluto-usb");
        usb.name = NADIR_TEXT("Pluto USB");
        usb.note = NADIR_TEXT("ADALM-PLUTO over its USB port");
        usb.caps = plutoCaps();
        usb.order = 4;
        return {ip, usb};
    }

    // Nothing to configure in the panel: the address is the station's, kept on the Settings page,
    // and the backend is the entry. An empty list is the normal answer for a device whose only
    // settings are the ones every receiver shares.
    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id == QStringLiteral("pluto")) {
            auto* adapter = new nadir::sdr::ReceiverAdapter<PlutoReceiver>(nadir::sdk::ReceiverRequest{});
            adapter->describe(QStringLiteral("pluto"), QStringLiteral("Pluto IP"), plutoCaps());
            return adapter;
        }
        if (id == QStringLiteral("pluto-usb")) {
            auto* adapter = new PlutoUsbAdapter;
            adapter->describe(QStringLiteral("pluto-usb"), QStringLiteral("Pluto USB"), plutoCaps());
            return adapter;
        }
        return nullptr;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }
};

}  // namespace

#include "sdr_pluto.moc"
