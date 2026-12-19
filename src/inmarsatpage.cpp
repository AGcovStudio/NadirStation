#include "inmarsatpage.h"
#include "constellationwidget.h"
#include "spectrumwidget.h"
#include "uikit.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFont>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QScrollArea>
#include <QFrame>
#include <QRegularExpression>
#include <QTableWidget>
#include <QTabWidget>
#include <QTextBrowser>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <utility>
#include <cstring>

namespace {
using nadirstation::ui::label;

QDoubleSpinBox* number(double value, double min, double max, int decimals, const QString& units) {
    auto* box = new QDoubleSpinBox;
    box->setRange(min, max);
    box->setDecimals(decimals);
    box->setValue(value);
    box->setSuffix(units);
    box->setKeyboardTracking(false);
    return box;
}

QString mhz(qint64 hz) {
    return QStringLiteral("%1 MHz").arg(double(hz) / 1e6, 0, 'f', 6);
}

QString jsonValue(const QJsonObject& obj, const QString& key) {
    const auto v = obj.value(key);
    return v.isDouble() ? QString::number(v.toInteger()) : QStringLiteral("—");
}
}

InmarsatPage::InmarsatPage(QWidget* parent) : QWidget(parent) {
    using namespace nadirstation::ui;
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(9);
    openOutput_ = new QPushButton(QStringLiteral("Open output"));
    openOutput_->setEnabled(false);
    layout->addWidget(pageHeader(QStringLiteral("Inmarsat"),
        QStringLiteral("BGAN forward link · 16-QAM · 151.2 ksym/s"), openOutput_));

    auto input = card(QStringLiteral("Input"));
    auto* source = new QHBoxLayout;
    file_ = new QLineEdit;
    file_->setObjectName(QStringLiteral("InmarsatRecording"));
    file_->setPlaceholderText(QStringLiteral("Path to an IQ recording (.cs16)"));
    browse_ = new QPushButton(QStringLiteral("Browse…"));
    decode_ = new QPushButton(QStringLiteral("Decode recording"));
    decode_->setObjectName(QStringLiteral("InmarsatDecode"));
    liveButton_ = new QPushButton(QStringLiteral("Start Pluto"));
    liveButton_->setObjectName(QStringLiteral("Primary"));
    stop_ = new QPushButton(QStringLiteral("Stop"));
    stop_->setEnabled(false);
    source->addWidget(file_, 1);
    for (auto* button : {browse_, decode_, liveButton_, stop_}) source->addWidget(button);
    input.body->addLayout(source);

    auto* settings = new QHBoxLayout;
    center_ = number(1552.0, 1525.0, 1559.0, 6, QStringLiteral(" MHz"));
    rate_ = number(1.5, .250, 12.0, 6, QStringLiteral(" MS/s"));
    gain_ = number(35., 0., 70., 1, QStringLiteral(" dB"));
    for (const auto& p : {std::pair{QStringLiteral("Center"), center_},
                          std::pair{QStringLiteral("Sample rate"), rate_},
                          std::pair{QStringLiteral("Pluto gain"), gain_}}) {
        settings->addWidget(label(p.first, "FieldLabel"));
        settings->addWidget(p.second);
        settings->addSpacing(6);
    }
    fullBlocks_ = new QCheckBox(QStringLiteral("Export all FEC blocks on file playback"));
    fullBlocks_->setToolTip(QStringLiteral("Live mode decodes the first FEC block of each frame, which carries the broadcast control data."));
    settings->addStretch();
    settings->addWidget(fullBlocks_);
    input.body->addLayout(settings);
    status_ = label(QStringLiteral("Choose a recording or start Pluto."), "CardHint");
    status_->setObjectName(QStringLiteral("InmarsatStatus"));
    status_->setWordWrap(true);
    input.body->addWidget(status_);
    layout->addWidget(input.frame);

    auto spectrumPanel = card(QStringLiteral("Frequency spectrum"), nullptr,
        QStringLiteral("Live Pluto and file replay · centre and sample rate follow the selected input"));
    spectrum_ = new SpectrumWidget;
    spectrum_->setMinimumHeight(120);
    spectrum_->setMaximumHeight(165);
    spectrum_->setSignalBandwidth(190000.0);
    spectrumPanel.body->addWidget(spectrum_);
    layout->addWidget(spectrumPanel.frame, 1);

    static constexpr std::array<qint64, 9> knownCarriers{
        1538100000, 1538300000, 1538700000, 1540500000, 1540900000,
        1541100000, 1542300000, 1551898267, 1552098298};
    auto carrierPanel = card(QStringLiteral("BGAN carriers"), nullptr,
        QStringLiteral("Each detected carrier has its own lock, Es/N₀, FEC/CRC counters and 16-QAM constellation."));
    auto* carrierScroll = new QScrollArea;
    carrierScroll->setWidgetResizable(true);
    carrierScroll->setFrameShape(QFrame::NoFrame);
    auto* carrierContents = new QWidget;
    auto* carrierGrid = new QGridLayout(carrierContents);
    carrierGrid->setContentsMargins(0, 0, 0, 0);
    carrierGrid->setHorizontalSpacing(8);
    carrierGrid->setVerticalSpacing(8);
    for (int i = 0; i < int(channels_.size()); ++i) {
        auto& channel = channels_[i];
        channel.enabled = new QCheckBox(QStringLiteral("Carrier %1").arg(i + 1));
        channel.enabled->setObjectName(QStringLiteral("InmarsatCarrierEnabled%1").arg(i));
        channel.enabled->setChecked(i >= 7);
        channel.tuning = number(double(knownCarriers[std::size_t(i)]) / 1e6, 1525.0, 1559.0, 6, QStringLiteral(" MHz"));
        channel.tuning->setObjectName(QStringLiteral("InmarsatCarrier%1").arg(i));
        auto panel = card(QString(), channel.tuning);
        panel.header->insertWidget(0, channel.enabled);
        channel.metrics = label(QStringLiteral("Waiting for signal"), "CardHint");
        panel.body->addWidget(channel.metrics);
        channel.constellation = new ConstellationWidget;
        channel.constellation->setTint(i == 0 ? QColor(113, 202, 180) : QColor(129, 173, 232));
        channel.constellation->setAnnotation(QStringLiteral("16-QAM constellation"), QStringLiteral("Waiting for synchronization"));
        channel.constellation->setMinimumHeight(190);
        channel.constellation->setMaximumHeight(300);
        panel.body->addWidget(channel.constellation, 1);
        carrierGrid->addWidget(panel.frame, i / 2, i % 2);
    }
    carrierScroll->setWidget(carrierContents);
    carrierScroll->setMinimumHeight(205);
    carrierScroll->setMaximumHeight(315);
    carrierPanel.body->addWidget(carrierScroll);
    layout->addWidget(carrierPanel.frame, 2);

    auto output = card(QStringLiteral("Broadcast packets"), nullptr, QStringLiteral("ETSI CRC verified"));
    auto* packetRow = new QHBoxLayout;
    packets_ = new QTableWidget(0, 7);
    packets_->setObjectName(QStringLiteral("InmarsatPackets"));
    packets_->setHorizontalHeaderLabels({QStringLiteral("Carrier"), QStringLiteral("Frame"),
        QStringLiteral("Spot beam"), QStringLiteral("Network controller"), QStringLiteral("Control channel"),
        QStringLiteral("FEC level"), QStringLiteral("Packet bytes")});
    packets_->verticalHeader()->hide();
    packets_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    packets_->setSelectionBehavior(QAbstractItemView::SelectRows);
    packets_->setSelectionMode(QAbstractItemView::SingleSelection);
    packets_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    packets_->setAlternatingRowColors(true);
    packetDetails_ = new QTabWidget;
    readable_ = new QTextBrowser;
    readable_->setOpenExternalLinks(false);
    readable_->setPlaceholderText(QStringLiteral("Select a packet to see what it contains."));
    packetDetails_->addTab(readable_, QStringLiteral("What this packet says"));
    hex_ = new QPlainTextEdit;
    hex_->setReadOnly(true);
    hex_->setPlaceholderText(QStringLiteral("Raw packet bytes are shown here."));
    hex_->setFont(QFont(QStringLiteral("Consolas")));
    packetRow->addWidget(packets_, 3);
    packetDetails_->addTab(hex_, QStringLiteral("Raw bytes"));
    packetRow->addWidget(packetDetails_, 2);
    output.body->addLayout(packetRow);
    layout->addWidget(output.frame, 2);

    worker_.setProcessChannelMode(QProcess::SeparateChannels);
    connect(browse_, &QPushButton::clicked, this, &InmarsatPage::chooseRecording);
    connect(file_, &QLineEdit::editingFinished, this, [this] { applyRecordingMetadata(file_->text()); });
    connect(decode_, &QPushButton::clicked, this, [this] { start(false); });
    connect(liveButton_, &QPushButton::clicked, this, [this] { start(true); });
    connect(stop_, &QPushButton::clicked, this, &InmarsatPage::stop);
    connect(openOutput_, &QPushButton::clicked, this, [this] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(directory_));
    });
    connect(packets_, &QTableWidget::currentCellChanged, this, [this](int rowIndex) {
        auto* cell = rowIndex >= 0 ? packets_->item(rowIndex, 0) : nullptr;
        readable_->setHtml(cell ? cell->data(Qt::UserRole + 1).toString() : QString());
        hex_->setPlainText(cell ? cell->data(Qt::UserRole).toString() : QString());
    });
    connect(&worker_, &QProcess::readyReadStandardOutput, this, [this] {
        pendingLines_ += worker_.readAllStandardOutput();
        qsizetype newline;
        while ((newline = pendingLines_.indexOf('\n')) >= 0) {
            const QByteArray line = pendingLines_.first(newline);
            pendingLines_.remove(0, newline + 1);
            parseLine(line);
        }
        if (pendingLines_.size() > (1 << 20)) showError(QStringLiteral("The BGAN decoder sent an invalid status record."));
    });
    connect(&worker_, &QProcess::readyReadStandardError, this, [this] {
        errors_ = (errors_ + worker_.readAllStandardError()).right(4096);
    });
    connect(&worker_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            showError(QStringLiteral("Could not start Python 3.11. Check the Inmarsat decoder dependencies."));
            setRunning(false);
        }
    });
    connect(&worker_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus) {
        if (live_) pluto_.stop();
        if (!error_.isEmpty()) {
            status_->setText(error_);
        } else if (stopping_) {
            status_->setText(QStringLiteral("Stopped. Received data is saved."));
        } else if (!finished_ || code != 0) {
            const auto err = QString::fromLocal8Bit(errors_).trimmed().section(QLatin1Char('\n'), -1).trimmed();
            status_->setText(err.isEmpty() ? QStringLiteral("The BGAN worker stopped unexpectedly.") : err);
        }
        setRunning(false);
    });
    connect(&pluto_, &PlutoReceiver::samplesReady, this,
            [this](const std::shared_ptr<std::vector<std::complex<float>>>& samples) {
        if (!live_ || worker_.state() != QProcess::Running) return;
        static_assert(sizeof(std::complex<float>) == 2 * sizeof(float));
        const auto bytes = qsizetype(samples->size() * sizeof(std::complex<float>));
        if (worker_.bytesToWrite() > qint64(rate_->value() * 1e6 * 8 * 2)) {
            showError(QStringLiteral("Decoding fell more than two seconds behind the receiver."));
            return;
        }
        const auto pushed = worker_.write(reinterpret_cast<const char*>(samples->data()), bytes);
        if (pushed != bytes) showError(QStringLiteral("The BGAN decoder could not accept the IQ stream."));
    }, Qt::QueuedConnection);
    connect(&pluto_, &PlutoReceiver::deviceConnected, this, [this](bool connected) {
        if (!live_ || stopping_) return;
        if (connected) status_->setText(QStringLiteral("Receiving from Pluto"));
        else if (!pluto_.isRunning()) showError(QStringLiteral("Pluto disconnected. Check the address and link."));
    });
    connect(&pluto_, &PlutoReceiver::spectrumReady, this,
            [this](const std::vector<float>& db, double sampleRate) {
        if (db.empty()) return;
        const double center = center_->value() * 1e6;
        spectrum_->setCenterFrequency(center);
        spectrum_->setSpectrum(db, float(sampleRate));
        emit spectrumReady(db, float(sampleRate), center);
    }, Qt::QueuedConnection);
}

InmarsatPage::~InmarsatPage() {
    pluto_.stop();
    worker_.disconnect(this);
    if (worker_.state() != QProcess::NotRunning) {
        worker_.closeWriteChannel();
        if (!worker_.waitForFinished(800)) {
            worker_.kill();
            worker_.waitForFinished(800);
        }
    }
}

void InmarsatPage::setStationAccess(std::function<QString()> root, std::function<QString()> ip,
                                  std::function<bool()> available) {
    outputRoot_ = std::move(root);
    plutoIp_ = std::move(ip);
    plutoAvailable_ = std::move(available);
}

bool InmarsatPage::usesPluto() const {
    return live_ || !pluto_.readyToStart();
}

void InmarsatPage::chooseRecording() {
    const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("Open Inmarsat IQ recording"),
        file_->text(), QStringLiteral("CS16 IQ (*.cs16);;All files (*)"));
    if (path.isEmpty()) return;
    file_->setText(path);
    applyRecordingMetadata(path);
}

void InmarsatPage::applyRecordingMetadata(const QString& path) {
    static const QRegularExpression pattern(QStringLiteral("(\\d+)SPS_(\\d+)Hz"),
                                            QRegularExpression::CaseInsensitiveOption);
    const auto match = pattern.match(QFileInfo(path.trimmed()).fileName());
    if (!match.hasMatch()) return;
    rate_->setValue(match.captured(1).toDouble() / 1e6);
    center_->setValue(match.captured(2).toDouble() / 1e6);
    static constexpr std::array<qint64, 9> knownCarriers{
        1538100000, 1538300000, 1538700000, 1540500000, 1540900000,
        1541100000, 1542300000, 1551898267, 1552098298};
    const double halfBandwidth = rate_->value() * 500000.0;
    int selected = 0;
    for (int i = 0; i < int(channels_.size()); ++i) {
        const double carrierHz = double(knownCarriers[std::size_t(i)]);
        const bool inBand = std::abs(carrierHz - center_->value() * 1e6) + 105000.0 < halfBandwidth;
        channels_[std::size_t(i)].enabled->setChecked(inBand);
        if (inBand) ++selected;
    }
    status_->setText(QStringLiteral("File settings read · %1 MS/s at %2 MHz · %3 known BGAN carriers in band.")
        .arg(rate_->value(), 0, 'f', 3).arg(center_->value(), 0, 'f', 6).arg(selected));
}

void InmarsatPage::start(bool live) {
    if (worker_.state() != QProcess::NotRunning) return;
    const auto sampleRate = qRound64(rate_->value() * 1e6);
    const auto centerHz = qRound64(center_->value() * 1e6);
    QStringList frequencies;
    for (auto& channel : channels_) {
        channel.frequency = 0;
        if (!channel.enabled->isChecked()) continue;
        channel.frequency = qRound64(channel.tuning->value() * 1e6);
        if (std::abs(channel.frequency - centerHz) + 105000 >= sampleRate / 2) {
            status_->setText(QStringLiteral("%1 is outside the usable input bandwidth.").arg(mhz(channel.frequency)));
            return;
        }
        const auto hz = QString::number(channel.frequency);
        if (frequencies.contains(hz)) {
            status_->setText(QStringLiteral("Select a different frequency for each carrier."));
            return;
        }
        frequencies << hz;
    }
    if (frequencies.isEmpty()) {
        status_->setText(QStringLiteral("Enable a carrier to decode."));
        return;
    }
    const QFileInfo input(file_->text());
    if (!live && (!input.isFile() || input.size() < 4 || (input.size() % 4) != 0)) {
        status_->setText(QStringLiteral("Choose a nonempty CS16 recording."));
        return;
    }
    if (live && (!pluto_.readyToStart() || !plutoAvailable_ || !plutoAvailable_())) {
        status_->setText(QStringLiteral("Stop the Live receiver before using Pluto here."));
        return;
    }

    const QDir backend(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("resources/inmarsat")));
    const QString script = backend.filePath(QStringLiteral("bgan_stream.py"));
    if (!QFileInfo::exists(script)) {
        status_->setText(QStringLiteral("The Inmarsat decoder resources are missing."));
        return;
    }
    const QDir annex(backend.filePath(QStringLiteral("DecBGAN/annex")));
    if (!QFileInfo::exists(annex.filePath(QStringLiteral("ts_1027440201_AnnexC1_v010101p0/F80T45XL3_TCI.TXT"))) ||
        !QFileInfo::exists(annex.filePath(QStringLiteral("ts_1027440201_AnnexC2_v010101p0/F80T45XL3_CIPM.TXT")))) {
        status_->setText(QStringLiteral("Missing ETSI Annex C tables. Run setup_annex.py in resources/inmarsat."));
        return;
    }
    const QString base = outputRoot_ ? outputRoot_() : QDir::homePath();
    directory_ = QDir(base).filePath(QStringLiteral("Inmarsat/%1").arg(QDateTime::currentDateTimeUtc()
                                                     .toString(QStringLiteral("yyyyMMdd_HHmmss_zzz'Z'"))));
    if (!QDir().mkpath(directory_)) {
        status_->setText(QStringLiteral("Could not create the Inmarsat output folder."));
        return;
    }

    QStringList args;
#ifdef Q_OS_WIN
    worker_.setProgram(QStringLiteral("py"));
    args << QStringLiteral("-3.11");
#else
    worker_.setProgram(QStringLiteral("python3"));
#endif
    args << QStringLiteral("-u") << script << QStringLiteral("--rate") << QString::number(sampleRate)
         << QStringLiteral("--center") << QString::number(centerHz)
         << QStringLiteral("--output") << directory_;
    if (!live) {
        args << QStringLiteral("--input") << input.absoluteFilePath();
        if (fullBlocks_->isChecked()) args << QStringLiteral("--all-blocks");
    }
    args << QStringLiteral("--carrier") << frequencies;
    worker_.setArguments(args);
    worker_.setWorkingDirectory(backend.absolutePath());
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("BGAN_NO_UPDATE_CHECK"), QStringLiteral("1"));
    env.insert(QStringLiteral("OPENBLAS_NUM_THREADS"), QStringLiteral("1"));
    env.insert(QStringLiteral("NUMBA_CACHE_DIR"), QDir::temp().filePath(QStringLiteral("NadirStation-inmarsat-numba")));
    env.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
    worker_.setProcessEnvironment(env);
    pendingLines_.clear();
    errors_.clear();
    error_.clear();
    live_ = live;
    stopping_ = false;
    finished_ = false;
    packets_->setRowCount(0);
    hex_->clear();
    for (auto& channel : channels_) {
        channel.constellation->setPoints({});
        channel.metrics->setText(channel.enabled->isChecked() ? QStringLiteral("Acquiring") : QStringLiteral("Disabled"));
    }
    status_->setText(QStringLiteral("Starting the BGAN decoder…"));
    openOutput_->setEnabled(true);
    setRunning(true);
    worker_.start(QIODevice::ReadWrite);
}

void InmarsatPage::beginPluto() {
    if (!plutoAvailable_ || !plutoAvailable_()) {
        showError(QStringLiteral("Another receiver opened before Pluto was ready."));
        return;
    }
    const double fs = rate_->value() * 1e6;
    pluto_.setIp(plutoIp_ ? plutoIp_() : QStringLiteral(NADIRSTATION_DEFAULT_PLUTO_IP));
    pluto_.setParameters(center_->value() * 1e6, fs, fs, gain_->value());
    pluto_.setDcBlocking(true);
    if (!pluto_.start()) showError(QStringLiteral("Could not start Pluto."));
}

void InmarsatPage::stop() {
    stopping_ = true;
    if (live_) {
        pluto_.stop();
        worker_.closeWriteChannel();
        status_->setText(QStringLiteral("Finishing queued frames…"));
    } else if (worker_.state() != QProcess::NotRunning) {
        worker_.kill();
    }
}

void InmarsatPage::setRunning(bool running) {
    for (QWidget* w : std::array<QWidget*, 8>{file_, browse_, decode_, liveButton_, rate_, center_, gain_, fullBlocks_})
        w->setEnabled(!running);
    for (auto& channel : channels_) {
        channel.enabled->setEnabled(!running);
        channel.tuning->setEnabled(!running);
    }
    stop_->setEnabled(running);
    if (!running) live_ = false;
}

void InmarsatPage::showError(const QString& message) {
    error_ = message;
    status_->setText(error_);
    if (live_) pluto_.stop();
    if (worker_.state() != QProcess::NotRunning) worker_.kill();
}

void InmarsatPage::parseLine(const QByteArray& line) {
    const auto doc = QJsonDocument::fromJson(line);
    if (!doc.isObject()) return;
    const auto obj = doc.object();
    const auto type = obj.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("ready")) {
        if (stopping_) return;
        if (live_) beginPluto();
        else status_->setText(QStringLiteral("Decoding recording"));
    } else if (type == QStringLiteral("error")) {
        showError(obj.value(QStringLiteral("message")).toString());
    } else if (type == QStringLiteral("done")) {
        finished_ = true;
        if (!live_) status_->setText(QStringLiteral("Complete · %1 seconds processed")
                                      .arg(obj.value(QStringLiteral("seconds")).toDouble(), 0, 'f', 2));
    } else if (type == QStringLiteral("spectrum")) {
        const auto values = obj.value(QStringLiteral("db")).toArray();
        std::vector<float> db;
        db.reserve(values.size());
        for (const auto& value : values) db.push_back(float(value.toDouble(-120.0)));
        const float sampleRate = float(obj.value(QStringLiteral("sample_rate")).toDouble());
        const double center = obj.value(QStringLiteral("center_hz")).toDouble();
        if (!db.empty() && sampleRate > 0) {
            spectrum_->setCenterFrequency(center);
            spectrum_->setSpectrum(db, sampleRate);
            emit spectrumReady(db, sampleRate, center);
        }
    } else if (type == QStringLiteral("packet")) {
        includePacket(obj);
    } else if (type == QStringLiteral("carrier")) {
        const auto hz = obj.value(QStringLiteral("hz")).toInteger();
        for (auto& channel : channels_) {
            if (channel.frequency != hz) continue;
            const auto snr = obj.value(QStringLiteral("snr"));
            const bool locked = obj.value(QStringLiteral("locked")).toBool();
            channel.metrics->setText(QStringLiteral("%1   ·   %2   ·   %3 frames   ·   %4 FEC   ·   %5 CRC")
                .arg(locked ? QStringLiteral("Locked") : QStringLiteral("Acquiring"),
                     snr.isDouble() ? QStringLiteral("Es/N₀ %1 dB").arg(snr.toDouble(), 0, 'f', 1) : QStringLiteral("Es/N₀ —"),
                     jsonValue(obj, QStringLiteral("frames")), jsonValue(obj, QStringLiteral("fec")),
                     jsonValue(obj, QStringLiteral("crc"))));
            const auto points = obj.value(QStringLiteral("points")).toArray();
            std::vector<std::complex<float>> iq;
            iq.reserve(points.size());
            for (const auto& value : points) {
                const auto pair = value.toArray();
                if (pair.size() == 2) iq.emplace_back(float(pair[0].toDouble()), float(pair[1].toDouble()));
            }
            if (!iq.empty() || !locked) channel.constellation->setPoints(iq);
            channel.constellation->setAnnotation(QStringLiteral("16-QAM constellation"), mhz(hz));
        }
    }
}

void InmarsatPage::includePacket(const QJsonObject& obj) {
    if (packets_->rowCount() == 250) packets_->removeRow(249);
    packets_->insertRow(0);
    const auto hz = obj.value(QStringLiteral("hz")).toInteger();
    const QStringList columns{mhz(hz),
        obj.contains(QStringLiteral("frame_number")) ? jsonValue(obj, QStringLiteral("frame_number"))
                                                      : QStringLiteral("IQ %1").arg(jsonValue(obj, QStringLiteral("frame"))),
        jsonValue(obj, QStringLiteral("beam")), jsonValue(obj, QStringLiteral("rnc_id")),
        obj.contains(QStringLiteral("bct"))
            ? QStringLiteral("BCt %1 · bearer %2").arg(jsonValue(obj, QStringLiteral("bct")), jsonValue(obj, QStringLiteral("bearer")))
            : QStringLiteral("—"),
        obj.value(QStringLiteral("coding")).toString(),
        jsonValue(obj, QStringLiteral("size"))};
    auto raw = QByteArray::fromHex(obj.value(QStringLiteral("hex")).toString().toLatin1());
    QStringList lines;
    const auto type = obj.contains(QStringLiteral("frame_number")) ? QStringLiteral("BGAN Bulletin Board") : QStringLiteral("BGAN broadcast control packet");
    QString summary = QStringLiteral("<h3>%1</h3><p>CRC-16 check: <b>valid</b> · %2 bytes decoded.</p>")
        .arg(type).arg(jsonValue(obj, QStringLiteral("size")));
    summary += QStringLiteral("<p>This is network control information sent to BGAN terminals. It is not a user file or message payload.</p>");
    lines << QStringLiteral("%1  |  CRC-16 valid").arg(type);
    if (obj.contains(QStringLiteral("frame_number"))) {
        summary += QStringLiteral("<table cellspacing='6'><tr><td><b>Frame counter</b></td><td>%1</td><td>Advances every 80 ms and wraps after 4095.</td></tr>")
            .arg(jsonValue(obj, QStringLiteral("frame_number")));
        summary += QStringLiteral("<tr><td><b>Spot beam ID</b></td><td>%1</td><td>Beam carrying this regional forward link.</td></tr>")
            .arg(jsonValue(obj, QStringLiteral("beam")));
        summary += QStringLiteral("<tr><td><b>RNC ID</b></td><td>%1</td><td>Radio Network Controller identifier.</td></tr>")
            .arg(jsonValue(obj, QStringLiteral("rnc_id")));
        summary += QStringLiteral("<tr><td><b>Network version</b></td><td>%1</td><td>Protocol version announced by the network.</td></tr>")
            .arg(jsonValue(obj, QStringLiteral("network_version")));
        summary += QStringLiteral("<tr><td><b>Forward bearer ID</b></td><td>%1</td><td>Bearer described by this broadcast.</td></tr>")
            .arg(jsonValue(obj, QStringLiteral("bearer")));
        summary += QStringLiteral("<tr><td><b>BCt channel ID</b></td><td>%1</td><td>Bearer-control channel number.</td></tr></table>")
            .arg(jsonValue(obj, QStringLiteral("bct")));
        lines << QStringLiteral("Frame counter %1 (80 ms frames; wraps at 4095)").arg(jsonValue(obj, QStringLiteral("frame_number")));
        lines << QStringLiteral("Spot beam ID %1  ·  RNC ID %2 (Radio Network Controller)").arg(
            jsonValue(obj, QStringLiteral("beam")), jsonValue(obj, QStringLiteral("rnc_id")));
        lines << QStringLiteral("Network version %1  ·  forward bearer %2  ·  BCt channel %3").arg(
            jsonValue(obj, QStringLiteral("network_version")), jsonValue(obj, QStringLiteral("bearer")),
            jsonValue(obj, QStringLiteral("bct")));
        const auto avps = obj.value(QStringLiteral("avps")).toArray();
        if (!avps.isEmpty()) {
            summary += QStringLiteral("<h4>Announced parameters</h4><ul>");
            lines << QStringLiteral("Announced bearer parameters:");
            for (const auto& value : avps) {
                const auto avp = value.toObject();
                const auto name = avp.value(QStringLiteral("name")).toString();
                const auto display = name.isEmpty()
                    ? QStringLiteral("Protocol parameter 0x%1").arg(avp.value(QStringLiteral("type")).toInt(), 2, 16, QLatin1Char('0')).toUpper()
                    : name;
                const auto hexValue = avp.value(QStringLiteral("hex")).toString().toUpper();
                summary += QStringLiteral("<li><b>%1</b>: %2</li>").arg(display.toHtmlEscaped(), hexValue.toHtmlEscaped());
                lines << QStringLiteral("  %1: %2").arg(display, hexValue);
            }
            summary += QStringLiteral("</ul>");
        }
        const auto rates = obj.value(QStringLiteral("fec_rates")).toArray();
        if (!rates.isEmpty()) {
            QStringList rateSummary;
            for (const auto& value : rates) {
                const auto rate = value.toObject();
                rateSummary << QStringLiteral("block %1 → %2").arg(rate.value(QStringLiteral("block")).toInt() + 1)
                    .arg(rate.value(QStringLiteral("level")).toString());
            }
            summary += QStringLiteral("<p><b>Forward-link FEC plan</b>: %1. The receiver uses soft-decision decoding.</p>")
                .arg(rateSummary.join(QStringLiteral("; ")).toHtmlEscaped());
            lines << QStringLiteral("FEC coding levels: %1").arg(rateSummary.join(QStringLiteral("; ")));
        }
        if (obj.contains(QStringLiteral("board_confirmed")) && !obj.value(QStringLiteral("board_confirmed")).toBool())
            summary += QStringLiteral("<p><i>Header fields are provisional until the same frame counter confirms across repeated bulletins.</i></p>");
    }
    for (qsizetype i = 0; i < raw.size(); i += 16)
        lines << QString::fromLatin1(raw.sliced(i, std::min<qsizetype>(16, raw.size() - i)).toHex(' '));
    for (int c = 0; c < columns.size(); ++c) {
        auto* item = new QTableWidgetItem(columns[c]);
        item->setTextAlignment(Qt::AlignCenter);
        if (c == 0) {
            item->setData(Qt::UserRole, lines.join(QLatin1Char('\n')));
            item->setData(Qt::UserRole + 1, summary);
        }
        packets_->setItem(0, c, item);
    }
    if (packets_->rowCount() == 1) packets_->selectRow(0);
}
