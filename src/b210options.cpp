#include "b210options.h"
#include "uikit.h"

#include <QComboBox>
#include <QLineEdit>
#include <QRegularExpression>
#include <QSettings>
#include <cmath>

namespace {
struct Choice {
    const char* key;
    const char* label;
    const char* first;
    const char* second;
    const char* tooltip;
    bool UhdReceiver::Parameters::*parameter;
};

constexpr Choice choices[] = {
    {"channel", "RX channel", "A (RX 1)", "B (RX 2)", "", &UhdReceiver::Parameters::secondChannel},
    {"antenna", "Antenna port", "RX2", "TX/RX", "", &UhdReceiver::Parameters::sharedAntenna},
    {"wire", "USB sample format", "16-bit (sc16)", "8-bit (sc8)",
     "USB transport format. Recording format is selected separately.", &UhdReceiver::Parameters::eightBitWire},
};
constexpr auto serialKey = "serial";
}  // namespace

B210Options::B210Options(QWidget* parent) : QWidget(parent) {
    nadirstation::ui::Form form(this);
    QSettings settings(QStringLiteral("AGcov"), QStringLiteral("NadirStation"));
    settings.beginGroup(QStringLiteral("b210"));
    serial_ = new QLineEdit(settings.value(QLatin1String(serialKey)).toString());
    serial_->setPlaceholderText(QStringLiteral("Automatic"));
    serial_->setToolTip(QStringLiteral("Optional UHD device serial. Enter one when multiple USRPs are connected."));
    form.row(QStringLiteral("Device serial"), serial_);

    for (const auto& choice : choices) {
        auto* widget = new QComboBox;
        widget->addItem(QString::fromLatin1(choice.first), false);
        widget->addItem(QString::fromLatin1(choice.second), true);
        widget->setToolTip(QString::fromLatin1(choice.tooltip));
        widget->setCurrentIndex(settings.value(QLatin1String(choice.key)).toInt() == 1 ? 1 : 0);
        form.row(QString::fromLatin1(choice.label), widget);
        choices_.append(widget);
    }
}

QString B210Options::readAndSave(UhdReceiver::Parameters& parameters) const {
    using Limits = UhdReceiver::Limits;
    const auto serial = serial_->text().trimmed();
    static const QRegularExpression serialPattern(QStringLiteral("^[A-Za-z0-9_-]+$"));
    if (!serial.isEmpty() && !serialPattern.match(serial).hasMatch()) {
        return QStringLiteral("Enter a valid USRP serial number, or leave it empty for automatic selection.");
    }
    if (!std::isfinite(parameters.sampleRate) || !std::isfinite(parameters.frequencyShiftHz) ||
        parameters.sampleRate < Limits::minSampleRate || parameters.sampleRate > Limits::maxSampleRate ||
        std::abs(parameters.frequencyShiftHz) >= Limits::maxShiftFraction * parameters.sampleRate) {
        return QStringLiteral("Choose %1 to %2 MS/s and a frequency shift within ±%3% of the sample rate.")
            .arg(Limits::minSampleRate / 1e6).arg(Limits::maxSampleRate / 1e6).arg(100 * Limits::maxShiftFraction);
    }

    QSettings settings(QStringLiteral("AGcov"), QStringLiteral("NadirStation"));
    settings.beginGroup(QStringLiteral("b210"));
    parameters.serial = serial;
    settings.setValue(QLatin1String(serialKey), serial);
    qsizetype index = 0;
    for (const auto& choice : choices) {
        const bool value = choices_.at(index++)->currentData().toBool();
        parameters.*choice.parameter = value;
        settings.setValue(QLatin1String(choice.key), int(value));
    }
    return {};
}
