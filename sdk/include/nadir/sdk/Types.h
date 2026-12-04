// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// Types that cross the plugin boundary.
//
// Everything here must stay usable from a DLL built by the same compiler and Qt version as the
// host (see README, "Plugins"). Only Qt and the C++ standard library types are used, so a plugin
// does not have to link against the application itself: this header is the whole contract.

#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>
#include <complex>
#include <cstddef>
#include <memory>
#include <vector>

// Marks a string as interface text without translating it here. A plugin declares its display name
// when it registers, which happens before any page exists; the page translates the name when it
// shows it, because that is where the language is known. The marker exists so the extractor
// (tools/extract_strings.py) can find these strings and put them in the language file -- without it
// a translated name would silently fall back to English.
#define NADIR_TEXT(text) text

namespace nadir::sdk {

// Bumped whenever a virtual interface in this directory changes in a way that breaks an existing
// binary. The host refuses a plugin that reports a different number instead of calling through a
// shifted vtable, which would crash somewhere unrelated several seconds later.
inline constexpr int kAbiVersion = 4;

// One block of baseband: interleaved I/Q as complex<float>, the unit every stage of the receive
// chain works on. Shared because the capture thread, the ingress queue and the pipeline all hold
// the same block; the last holder frees it.
using SampleBlock = std::vector<std::complex<float>>;
using SampleBlockPtr = std::shared_ptr<SampleBlock>;

enum class Level { Info = 0, Warn = 1, Error = 2 };

// Everything a receiver needs to open a device. A receiver reads only the fields its capabilities
// advertise; the rest are ignored, so adding a field here cannot break an existing driver.
struct ReceiverRequest {
    double frequencyHz = 1687500000.0;
    double sampleRate = 6000000.0;
    double bandwidthHz = 0.0;          // 0: let the driver choose
    double gainDb = 35.0;
    int deviceIndex = 0;
    bool autoBiasTee = true;           // RTL-SDR
    bool antennaPower = false;         // HackRF
    bool usb = false;                  // Pluto over USB instead of the network
    bool dcBlocking = false;
    double frequencyShiftHz = 0.0;     // tune away, then mix back (issue #4)
    QString address;                   // Pluto IP, SatDump host
    quint16 port = 5656;               // SatDump
    QString filePath;                  // WAV / raw capture
    double playbackFactor = 1.0;
    double fraction = 1.0;             // file input: how much of the recording to play (1.0 = all)
    double rawFallbackRate = 0.0;
    std::size_t fftSize = 2048;
    int spectrumWindow = 0;            // nadir::dsp::SpectrumWindow
    // HackRF splits one gain figure over three stages; the panel sets them individually.
    bool gainStagesSet = false;
    bool rfAmplifier = false;
    int lnaGainDb = 0;
    int vgaGainDb = 0;
    // Everything the receiver's own panel collects, under the keys the plugin declared in
    // IReceiverPlugin::fields(). A plugin reads only its own keys, so a driver that needs a setting
    // no other driver has never makes the host know what it means. The named fields above stay as
    // the fallback for callers that do not render a panel (tools, command line).
    QVariantMap extras;
};

// What a driver can do, so the receive panel can enable exactly the controls that apply.
struct ReceiverCaps {
    bool live = true;                  // false: file playback
    bool network = false, usb = false, file = false;
    bool gain = true, biasTee = false, antennaPower = false;
    bool dcBlocking = true, frequencyShift = true;
    bool adjustableSampleRate = true;
    // The RF bandwidth box: false for a driver that has no filter to set (a recording, a server
    // that follows its own device).
    bool adjustableBandwidth = true;
    bool reportsSpectrum = false;
    // Highest rate the device accepts, 0 = no limit this build knows about. The host uses it to
    // refuse a service that needs more, with the device's own name in the message rather than a
    // table of devices in the source.
    double maxSampleRate = 0.0;
    // The container the device delivers natively ("cu8", "cs16"), used by IQ recording when the
    // format is set to Auto. Empty: the recording default.
    QString nativeFormat;
    // The device is reached at an address the operator types (a network server): the host refuses
    // to start with the field empty rather than opening it and failing asynchronously.
    bool requiresAddress = false;
    QString note;
};

// One setting a receiver wants in its panel. The plugin declares the field; the host draws it,
// persists it and hands the value back in ReceiverRequest::extras. Declared rather than drawn by
// the plugin so a driver stays a driver: no widget, no stylesheet, no translation of its own.
enum class DeviceFieldType {
    Integer,    // spin box, minimum..maximum step
    Decimal,    // spin box with `decimals`
    Boolean,    // check box
    Text,       // line edit, `secret` masks it
    Choice,     // combo box: options[i] is stored, optionLabels[i] is shown
    FilePath,   // line edit with a browse button
};

struct DeviceField {
    QString key;                     // the extras key; unique within one receiver
    QString label;                   // shown left of the control; translate it like any other text
    DeviceFieldType type = DeviceFieldType::Text;
    QVariant defaultValue;
    double minimum = 0.0;
    double maximum = 100.0;
    double step = 1.0;
    int decimals = 0;
    QString suffix;
    QStringList options;             // Choice: values as text, in display order
    QStringList optionLabels;        // Choice: shown text; empty means use `options`
    QString note;                    // tool tip
    bool secret = false;             // Text: mask what is typed
};

// The operator's selection, resolved from resources/satellites.json by the host and handed to the
// pipeline. A pipeline never reads the application's settings itself.
struct SessionConfig {
    QString satelliteName;             // "GK-2A HRIT"
    QString outputRoot = QStringLiteral("NadirStationDATA");
    QString frameExportDir;            // empty: frames are not exported
    QString gk2aKeyPath;
    QString sourceLabel = QStringLiteral("Unknown");
    double sampleRate = 6000000.0;
    double symbolRate = 0.0;
    float rrcAlpha = 0.5f;
    float pllBandwidth = 0.02f;
};

// One entry for the satellite list, read from resources/satellites.json.
struct SatelliteProfile {
    QString id;                        // "gk2a-hrit"
    QString name;                      // "GK-2A HRIT"
    QString pipeline;                  // plugin id that decodes it
    double frequencyHz = 0.0;
    double symbolRate = 0.0;
    double defaultSampleRate = 0.0;
    QStringList receivers;             // receiver ids that can feed it
    QString note;
};

struct ReceiverInfo {
    QString id, name, note;
    ReceiverCaps caps;
    // Where the entry sits in the Input list. The receivers that shipped before the plugin split
    // keep the positions the list had (0 Pluto, 1 RTL-SDR, 2 file, 3 HackRF, 4 Pluto USB, 5
    // SatDump), and a new driver gets 100 unless it asks otherwise -- so a plugin added later
    // appears after them instead of reordering the panel under the operator.
    int order = 100;
};
struct PipelineInfo { QString id, name, note; };

}  // namespace nadir::sdk
