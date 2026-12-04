// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The SatDump SDR Server input, as a plugin.
//
// The driver itself is unchanged: this file only reports what it is and wraps it in the adapter.
#include "DeviceFields.h"
#include "ReceiverAdapter.h"

#include <nadir/sdk/IReceiver.h>

#include <QObject>

namespace {

class SatDumpReceiverPlugin final : public QObject, public nadir::sdk::IReceiverPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.receiver/1.0")
    Q_INTERFACES(nadir::sdk::IReceiverPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::ReceiverInfo> receivers() const override {
        nadir::sdk::ReceiverInfo info;
        info.id = QStringLiteral("satdump");
        info.name = NADIR_TEXT("SatDump SDR Server");
        info.note = NADIR_TEXT("IQ stream from a SatDump SDR server");
        info.caps = caps();
        info.order = 5;
        return {info};
    }

    QList<nadir::sdk::DeviceField> fields(const QString& id) const override {
        if (id != QStringLiteral("satdump")) return {};
        using namespace nadir::sdr;
        nadir::sdk::DeviceField port = number("port", NADIR_TEXT("Server port"), 5656, 1, 65535, 1);
        nadir::sdk::DeviceField device = number("device", NADIR_TEXT("SDR index"), 0, 0, 255, 1);
        device.note = NADIR_TEXT("Position in the SDR list the server reports, counting from 0.");
        return {
            text("host", NADIR_TEXT("Server host"), QStringLiteral("127.0.0.1"),
                 NADIR_TEXT("Host name or address of the machine running the SatDump SDR server.")),
            port,
            device,
        };
    }

    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id != QStringLiteral("satdump")) return nullptr;
        auto* adapter = new nadir::sdr::ReceiverAdapter<SatDumpReceiver>(nadir::sdk::ReceiverRequest{});
        adapter->describe(QStringLiteral("satdump"), QStringLiteral("SatDump SDR Server"), caps());
        return adapter;
    }

private:
    static nadir::sdk::ReceiverCaps caps() {
        nadir::sdk::ReceiverCaps c;
        c.live = true; c.network = true; c.gain = false;
        c.dcBlocking = true; c.frequencyShift = true; c.reportsSpectrum = true;
        c.adjustableBandwidth = false;   // the server's own device decides its filter
        c.requiresAddress = true;
        return c;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }
};

}  // namespace

#include "sdr_satdump.moc"
