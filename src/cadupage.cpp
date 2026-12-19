#include "cadupage.h"
#include "elektroxrit.h"
#include "gk2ahritimages.h"
#include "meteorlrpt.h"
#include "metopmaps.h"
#include "polarinstruments.h"
#include "uikit.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QLocale>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>

#include <array>
#include <cstring>
#include <exception>
#include <functional>
#include <map>
#include <memory>

namespace {
enum Profile { ElektroLrit, ElektroHrit, Gk2aLrit, Gk2aHrit, MeteorLrpt, MetopAhrpt };
constexpr std::array profiles{
    "ELEKTRO-L LRIT", "ELEKTRO-L HRIT", "GK-2A LRIT", "GK-2A HRIT", "METEOR LRPT", "MetOp AHRPT"
};
constexpr int frameBytes = nadirstation::gk2a::kCaduBytes;
constexpr char asmMarker[] = "\x1a\xcf\xfc\x1d";

struct Channel {
    quint64 frames = 0, missing = 0, otherJumps = 0;
    quint32 last = 0;
};

struct Result {
    QString folder, error, mapStatus;
    quint64 sourceFrames = 0, read = 0, accepted = 0, rejected = 0, tailBytes = 0;
    quint64 files = 0, partialFiles = 0, imageFiles = 0, crcFailures = 0, writeFailures = 0;
    bool cancelled = false;
    std::map<std::pair<int, int>, Channel> channels;
};

QString summary(const Result& r, Profile profile) {
    const QLocale locale;
    const auto n = [&](quint64 value) { return locale.toString(value); };
    QString s = QStringLiteral("%1 frames read · %2 selected · %3 skipped").arg(n(r.read), n(r.accepted), n(r.rejected));
    if (profile != MetopAhrpt && profile != MeteorLrpt) {
        s += QStringLiteral(" · %1 xRIT files · %2 packet CRC failures").arg(n(r.files), n(r.crcFailures));
    }
    s += QStringLiteral(" · %1 images").arg(n(r.imageFiles));
    if (r.partialFiles) s += QStringLiteral(" · %1 partial xRIT").arg(n(r.partialFiles));
    if (r.tailBytes) s += QStringLiteral(" · %1 trailing bytes skipped").arg(n(r.tailBytes));
    if (r.writeFailures) s += QStringLiteral(" · %1 export failures").arg(n(r.writeFailures));
    if (!r.mapStatus.isEmpty()) s += QStringLiteral("\n") + r.mapStatus;
    return s;
}

bool matches(const nadirstation::gk2a::Vcdu& h, Profile profile) {
    if (h.version != 1) return false;
    const bool metop = h.spacecraftId >= 11 && h.spacecraftId <= 13;
    if (profile == MetopAhrpt) return metop;
    if (metop) return false;
    if (profile == Gk2aLrit || profile == Gk2aHrit) return h.spacecraftId == 195;
    if (profile == MeteorLrpt) return h.vcid == 5 || h.vcid == 63;
    return h.spacecraftId != 195;  // The two ELEKTRO-L profiles share the same transfer format.
}

bool writeFile(const QString& path, const QByteArray& data) {
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

struct MetopProducts {
    nadirstation::polar::AvhrrReader avhrr;
    nadirstation::polar::Imager imager{QStringLiteral("AVHRR"), 2048};
    nadirstation::polar::MetopInstruments instruments;

    void feed(const std::uint8_t* frame) {
        avhrr.feed(frame, imager);
        instruments.feed(frame);
    }

    void save(Result& result, const QString& input, const QString& tlePath) {
        const QString dir = QDir(result.folder).filePath(QStringLiteral("MetOp"));
        if (!QDir().mkpath(dir)) {
            ++result.writeFailures;
            return;
        }
        const auto first = imager.firstTime().toUTC();
        const int scid = instruments.spacecraftId();
        const auto orbit = nadirstation::polar::findMetopOrbit(scid, first, input, tlePath);
        const QString mapsDir = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("resources/maps"));
        instruments.setAscatContext(orbit.tle.name, orbit.tle.line1, orbit.tle.line2, mapsDir, false);
        QString avhrrMapStatus;
        const auto avhrrMaps = nadirstation::polar::saveMetopAvhrrMaps(imager, orbit, dir, mapsDir, avhrrMapStatus);
        const QStringList images = imager.save(dir, QStringLiteral("AVHRR")) + instruments.save(dir) + avhrrMaps;
        const QDateTime epoch = orbit.valid() ? QDateTime::fromMSecsSinceEpoch(qint64(orbit.epochUnix * 1000)).toUTC() : QDateTime{};
        result.mapStatus = orbit.valid()
            ? QStringLiteral("%1 · %2 · %3").arg(avhrrMapStatus, instruments.mapsLog(), instruments.ascatLog())
            : orbit.message;
        result.imageFiles = images.size();
        QJsonArray products;
        for (const auto& path : images) {
            const auto name = QFileInfo(path).fileName();
            const auto instrument = name.section(QLatin1Char('_'), 0, 0);
            products.append(QJsonObject{{QStringLiteral("path"), name},
                {QStringLiteral("type"), QStringLiteral("png")}, {QStringLiteral("instrument"), instrument}});
        }
        QJsonArray extras;
        for (const auto& name : QDir(dir).entryList({QStringLiteral("*.csv"), QStringLiteral("*.pgw")}, QDir::Files))
            extras.append(name);
        const QString sat = scid == 11 ? QStringLiteral("MetOp-B") : scid == 12 ? QStringLiteral("MetOp-A")
                          : scid == 13 ? QStringLiteral("MetOp-C") : QStringLiteral("MetOp");
        const QJsonObject observation{
            {QStringLiteral("schema"), QStringLiteral("NadirStation.Polar.Observation.v1")},
            {QStringLiteral("observation_timestamp"), (first.isValid() ? first : QDateTime::currentDateTimeUtc())
                .toString(QStringLiteral("yyyyMMdd_HHmmss"))},
            {QStringLiteral("first_line_utc"), first.toString(Qt::ISODateWithMs)},
            {QStringLiteral("satellite"), sat},
            {QStringLiteral("spacecraft_id"), scid},
            {QStringLiteral("service"), QStringLiteral("AHRPT")},
            {QStringLiteral("source"), QStringLiteral("CADU file")},
            {QStringLiteral("imager_lines"), imager.lines()},
            {QStringLiteral("cadus_read"), qint64(result.read)},
            {QStringLiteral("cadus_selected"), qint64(result.accepted)},
            {QStringLiteral("instruments"), instruments.summary()},
            {QStringLiteral("map_navigation"), QJsonObject{
                {QStringLiteral("tle_epoch_utc"), epoch.toString(Qt::ISODateWithMs)},
                {QStringLiteral("tle_source"), orbit.source},
                {QStringLiteral("tle_line1"), QString::fromStdString(orbit.tle.line1)},
                {QStringLiteral("tle_line2"), QString::fromStdString(orbit.tle.line2)},
                {QStringLiteral("status"), result.mapStatus}}},
            {QStringLiteral("products"), products},
            {QStringLiteral("other_files"), extras}};
        if (!writeFile(QDir(dir).filePath(QStringLiteral("MetOp_Observation.json")), QJsonDocument(observation).toJson()))
            ++result.writeFailures;
    }
};

Result decode(Profile profile, const QString& input, const QString& output,
              const QString& key, const QString& tlePath, bool rawOnly, const std::function<void(int, quint64)>& report) {
    using namespace nadirstation;
    Result result;
    QFile stream(input);
    if (!QFileInfo(input).isFile() || !stream.open(QIODevice::ReadOnly)) {
        result.error = QStringLiteral("Cannot open the input file.");
        return result;
    }

    const qint64 fileSize = stream.size();
    const qint64 wholeBytes = fileSize - fileSize % frameBytes;
    result.sourceFrames = wholeBytes / frameBytes;
    result.tailBytes = fileSize - wholeBytes;
    const auto probe = stream.peek(qMin(wholeBytes, qint64(64 * frameBytes)));
    bool recognized = false;
    std::vector<std::uint8_t> frame(frameBytes);
    for (qsizetype offset = 0; offset + frameBytes <= probe.size(); offset += frameBytes) {
        const auto* bytes = probe.constData() + offset;
        if (std::memcmp(bytes, asmMarker, 4) != 0) continue;
        std::memcpy(frame.data(), bytes, frameBytes);
        if (matches(gk2a::parseVcdu(frame), profile)) {
            recognized = true;
            break;
        }
    }
    if (!recognized) {
        result.error = QStringLiteral("No matching header in the first 64 frames. Select a matching satellite and an aligned 1024-byte, de-randomized CADU file.");
        return result;
    }

    if (!QDir().mkpath(output)) {
        result.error = QStringLiteral("Cannot create the output folder.");
        return result;
    }
    QTemporaryDir session(QDir(output).filePath(QStringLiteral("CADU_%1_XXXXXX")
        .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss")))));
    if (!session.isValid()) {
        result.error = QStringLiteral("Cannot create an output session folder.");
        return result;
    }
    session.setAutoRemove(false);
    result.folder = session.path();

    gk2a::LritFileAssembler assembler;
    assembler.setStrict(true);
    assembler.setLossTolerant(true);
    std::unique_ptr<elektro::XritProducts> elektroImages;
    std::unique_ptr<gk2a::HritImages> gkImages;
    std::unique_ptr<meteor::LrptImages> meteorImages;
    std::unique_ptr<MetopProducts> metop;
    const bool elektro = profile == ElektroLrit || profile == ElektroHrit;
    if (elektro && !rawOnly)
        elektroImages = std::make_unique<elektro::XritProducts>(profile == ElektroLrit ? QStringLiteral("LRIT") : QStringLiteral("HRIT"));
    if (profile == Gk2aHrit && !rawOnly) gkImages = std::make_unique<gk2a::HritImages>();
    if (profile == MeteorLrpt) meteorImages = std::make_unique<meteor::LrptImages>();
    if (profile == MetopAhrpt) metop = std::make_unique<MetopProducts>();

    const QString rawDir = QDir(result.folder).filePath(QStringLiteral("xRIT"));
    const auto consume = [&](gk2a::LritFile&& file) {
        ++result.files;
        if (!file.complete || !file.holes.empty()) ++result.partialFiles;
        if (elektroImages) {
            if (result.files % 3 == 0) elektroImages->drain();
            elektroImages->submit(std::move(file), result.folder);
            return;
        }
        auto name = QString::fromStdString(elektro ? elektro::parseXrit(file.bytes).annotation : file.fileName);
        for (auto& ch : name) {
            if (!(ch.isLetterOrNumber() || ch == u'.' || ch == u'-' || ch == u'_')) ch = u'_';
        }
        name = name.left(140);
        while (name.endsWith(u'.')) name.chop(1);
        if (name.isEmpty()) name = QStringLiteral("file.xrit");
        const QString path = QDir(rawDir).filePath(QStringLiteral("%1_%2").arg(result.files, 6, 10, QLatin1Char('0')).arg(name));
        const auto bytes = QByteArray::fromRawData(reinterpret_cast<const char*>(file.bytes.data()), qsizetype(file.bytes.size()));
        if (!QDir().mkpath(rawDir) || !writeFile(path, bytes)) ++result.writeFailures;
        if (gkImages) {
            if (result.files % 3 == 0) gkImages->drain();
            if (!gkImages->submit(std::move(file), result.folder, key)) ++result.writeFailures;
        }
    };

    QElapsedTimer progressTime;
    progressTime.start();
    int dataSpacecraft = -1;
    qint64 processed = 0;
    auto* thread = QThread::currentThread();
    while (processed < wholeBytes && !thread->isInterruptionRequested()) {
        const auto expected = qMin(qint64(256 * frameBytes), wholeBytes - processed);
        const auto chunk = stream.read(expected);
        if (chunk.size() != expected) {
            result.error = QStringLiteral("The input changed or could not be read. Results cover the frames read so far.");
            break;
        }
        for (qsizetype offset = 0; offset < chunk.size() && !thread->isInterruptionRequested(); offset += frameBytes) {
            const auto* bytes = chunk.constData() + offset;
            ++result.read;
            if (std::memcmp(bytes, asmMarker, 4) != 0) {
                ++result.rejected;
                continue;
            }
            std::memcpy(frame.data(), bytes, frameBytes);
            const auto h = gk2a::parseVcdu(frame);
            if (!matches(h, profile) || (dataSpacecraft >= 0 && h.spacecraftId != dataSpacecraft)) {
                ++result.rejected;
                continue;
            }
            ++result.accepted;
            if (h.vcid != 63 && dataSpacecraft < 0) dataSpacecraft = h.spacecraftId;
            auto& channel = result.channels[{h.spacecraftId, h.vcid}];
            if (channel.frames && h.vcid != 63) {
                const auto step = (h.counter - channel.last) & 0xffffffu;
                if (step > 1 && step < 0x800000u) channel.missing += step - 1;
                else if (step != 1) ++channel.otherJumps;
            }
            channel.last = h.counter;
            ++channel.frames;
            if (meteorImages) meteorImages->feed(frame);
            else if (metop) metop->feed(frame.data());
            else for (auto& file : assembler.feed(frame)) consume(std::move(file));
        }
        processed += chunk.size();
        if (progressTime.elapsed() >= 125) {
            report(int(1000.0 * processed / wholeBytes), result.read);
            progressTime.restart();
        }
    }
    result.cancelled = thread->isInterruptionRequested();
    report(-1, result.read);
    for (auto& file : assembler.flush()) consume(std::move(file));
    result.crcFailures = assembler.crcFailures;

    if (elektroImages) {
        elektroImages->finalize();
        for (const auto& observation : elektroImages->take().completed) result.imageFiles += observation.second.size();
        result.writeFailures += elektroImages->skippedImages() + elektroImages->archiveFailures();
    }
    if (gkImages) {
        gkImages->drain();
        gkImages->requestFinalize();
        gkImages->drain();
        for (const auto& observation : gkImages->takeCompleted()) result.imageFiles += observation.paths.size();
    }
    if (meteorImages && meteorImages->segments()) {
        result.imageFiles = (meteorImages->save(result.folder) + meteorImages->saveDerived(result.folder)).size();
    }
    if (metop && dataSpacecraft >= 0) metop->save(result, input, tlePath);
    QByteArray csv("SCID,VCID,Frames,Estimated missing,Other counter jumps\n");
    for (const auto& [ids, c] : result.channels) {
        csv += QStringLiteral("%1,%2,%3,%4,%5\n")
            .arg(ids.first).arg(ids.second).arg(c.frames).arg(c.missing).arg(c.otherJumps).toUtf8();
    }
    if (!writeFile(QDir(result.folder).filePath(QStringLiteral("cadu_channels.csv")), csv)) ++result.writeFailures;
    return result;
}

QWidget* pathRow(QLineEdit*& edit, const QString& name, QWidget* context, bool folder = false) {
    auto* row = new QWidget;
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    edit = new QLineEdit;
    edit->setObjectName(name);
    layout->addWidget(edit, 1);
    auto* browse = new QPushButton(QStringLiteral("Browse…"));
    layout->addWidget(browse);
    QObject::connect(browse, &QPushButton::clicked, context, [context, path = edit, folder, name] {
        QString selected;
        if (folder) {
            selected = QFileDialog::getExistingDirectory(context, QStringLiteral("Select output folder"), path->text());
        } else if (name == QStringLiteral("CaduKey")) {
            selected = QFileDialog::getOpenFileName(context, QStringLiteral("Select local GK-2A key file"),
                path->text(), QStringLiteral("Binary files (*.bin);;All files (*)"));
        } else if (name == QStringLiteral("CaduTle")) {
            selected = QFileDialog::getOpenFileName(context, QStringLiteral("Select MetOp orbit file"),
                path->text(), QStringLiteral("Orbit files (*.tle *.txt);;All files (*)"));
        } else {
            selected = QFileDialog::getOpenFileName(context, QStringLiteral("Open CADU file"),
                path->text(), QStringLiteral("CADU files (*.cadu *.bin);;All files (*)"));
        }
        if (!selected.isEmpty()) path->setText(QDir::toNativeSeparators(selected));
    });
    return row;
}
}  // namespace

CaduPage::CaduPage(const QString& outputRoot, QWidget* parent) : QWidget(parent) {
    using namespace nadirstation::ui;
    setObjectName(QStringLiteral("CaduDecoderPage"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 15, 18, 15);
    layout->setSpacing(12);
    layout->addWidget(pageHeader(QStringLiteral("CADU Decoder"),
        QStringLiteral("Decode 1024-byte, de-randomized CADU recordings from NadirStation or SatDump.")));

    auto setup = card();
    Form form;
    setup.body->addLayout(form.layout());
    profile_ = new QComboBox;
    profile_->setObjectName(QStringLiteral("CaduProfile"));
    for (const auto* name : profiles) profile_->addItem(QString::fromLatin1(name));
    form.row(QStringLiteral("Satellite"), profile_);
    form.row(QStringLiteral("Input file"), pathRow(input_, QStringLiteral("CaduInput"), this));
    form.row(QStringLiteral("Output folder"), pathRow(output_, QStringLiteral("CaduOutput"), this, true));
    input_->setPlaceholderText(QStringLiteral("Select a .cadu recording"));
    output_->setText(QDir::toNativeSeparators(QDir(outputRoot).filePath(QStringLiteral("CADU"))));
    exportMode_ = new QComboBox;
    exportMode_->setObjectName(QStringLiteral("CaduExport"));
    form.row(QStringLiteral("Export"), exportMode_);
    keyRow_ = pathRow(key_, QStringLiteral("CaduKey"), this);
    key_->setPlaceholderText(QStringLiteral("Optional for encrypted GK-2A images"));
    keyLabel_ = form.row(QStringLiteral("Local key file"), keyRow_);
    tleRow_ = pathRow(tle_, QStringLiteral("CaduTle"), this);
    tle_->setPlaceholderText(QStringLiteral("Automatic for maps, or choose a TLE near the observation"));
    tleLabel_ = form.row(QStringLiteral("Orbit file (TLE)"), tleRow_);
    layout->addWidget(setup.frame);

    auto results = card(QStringLiteral("Decode results"));
    auto* actions = new QHBoxLayout;
    start_ = new QPushButton(QStringLiteral("Decode"));
    start_->setObjectName(QStringLiteral("CaduStart"));
    stop_ = new QPushButton(QStringLiteral("Stop"));
    open_ = new QPushButton(QStringLiteral("Open output folder"));
    actions->addWidget(start_);
    actions->addWidget(stop_);
    actions->addStretch(1);
    actions->addWidget(open_);
    results.body->addLayout(actions);
    progress_ = new QProgressBar;
    progress_->setRange(0, 1000);
    progress_->setValue(0);
    results.body->addWidget(progress_);
    status_ = label(QStringLiteral("Select a recording to start."), "PageSubtitle");
    status_->setObjectName(QStringLiteral("CaduStatus"));
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    results.body->addWidget(status_);
    channels_ = new QTableWidget(0, 5);
    channels_->setObjectName(QStringLiteral("CaduChannels"));
    channels_->setHorizontalHeaderLabels({QStringLiteral("Spacecraft ID"), QStringLiteral("Virtual channel"),
        QStringLiteral("Frames"), QStringLiteral("Estimated missing"), QStringLiteral("Other counter jumps")});
    channels_->verticalHeader()->hide();
    channels_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    channels_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    channels_->setAlternatingRowColors(true);
    results.body->addWidget(channels_, 1);
    layout->addWidget(results.frame, 1);

    connect(profile_, &QComboBox::currentIndexChanged, this, [this] { updateProfile(); });
    connect(exportMode_, &QComboBox::currentIndexChanged, this, [this] {
        const bool showKey = profile_->currentIndex() == Gk2aHrit && exportMode_->currentIndex() == 0;
        keyRow_->setVisible(showKey);
        keyLabel_->setVisible(showKey);
    });
    connect(start_, &QPushButton::clicked, this, [this] { start(); });
    connect(stop_, &QPushButton::clicked, this, [this] {
        if (job_) job_->requestInterruption();
        stop_->setEnabled(false);
        status_->setText(QStringLiteral("Stopping and saving decoded results…"));
    });
    connect(open_, &QPushButton::clicked, this, [this] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(resultFolder_));
    });
    updateProfile();
    setBusy(false);
}

CaduPage::~CaduPage() {
    if (job_) {
        job_->requestInterruption();
        job_->wait();
    }
}

void CaduPage::updateProfile() {
    const int profile = profile_->currentIndex();
    exportMode_->clear();
    if (profile == MeteorLrpt) exportMode_->addItem(QStringLiteral("Images and derived products"));
    else if (profile == MetopAhrpt) exportMode_->addItem(QStringLiteral("Images, instrument data and maps"));
    else {
        if (profile != Gk2aLrit) exportMode_->addItem(QStringLiteral("Images and xRIT files"));
        exportMode_->addItem(QStringLiteral("xRIT files only"));
    }
    exportMode_->setEnabled(exportMode_->count() > 1);
    const bool showKey = profile == Gk2aHrit;
    keyRow_->setVisible(showKey);
    keyLabel_->setVisible(showKey);
    tleRow_->setVisible(profile == MetopAhrpt);
    tleLabel_->setVisible(profile == MetopAhrpt);
}

void CaduPage::setBusy(bool busy) {
    profile_->setEnabled(!busy);
    input_->parentWidget()->setEnabled(!busy);
    output_->parentWidget()->setEnabled(!busy);
    keyRow_->setEnabled(!busy);
    tleRow_->setEnabled(!busy);
    exportMode_->setEnabled(!busy && exportMode_->count() > 1);
    start_->setEnabled(!busy);
    stop_->setEnabled(busy);
    open_->setEnabled(!busy && !resultFolder_.isEmpty());
}

void CaduPage::start() {
    if (job_) return;
    const QString input = input_->text().trimmed();
    const QString output = output_->text().trimmed();
    const QString key = key_->text().trimmed();
    const QString tle = tle_->text().trimmed();
    if (input.isEmpty() || output.isEmpty()) {
        status_->setText(QStringLiteral("Select an input file and an output folder."));
        return;
    }
    const auto profile = static_cast<Profile>(profile_->currentIndex());
    const bool rawOnly = profile == Gk2aLrit || exportMode_->currentIndex() == 1;
    resultFolder_.clear();
    channels_->setRowCount(0);
    progress_->setRange(0, 1000);
    progress_->setValue(0);
    status_->setText(QStringLiteral("Reading CADUs…"));
    setBusy(true);

    auto result = std::make_shared<Result>();
    job_ = QThread::create([this, result, profile, input, output, key, tle, rawOnly] {
        const auto report = [this](int progress, quint64 count) {
            QMetaObject::invokeMethod(this, [this, progress, count] {
                if (progress < 0) {
                    progress_->setRange(0, 0);
                    if (stop_->isEnabled()) status_->setText(QStringLiteral("Saving products…"));
                    stop_->setEnabled(false);
                } else {
                    progress_->setValue(progress);
                    if (stop_->isEnabled()) status_->setText(QStringLiteral("%1 frames read").arg(QLocale().toString(count)));
                }
            }, Qt::QueuedConnection);
        };
        try {
            *result = decode(profile, input, output, key, tle, rawOnly, report);
        } catch (const std::exception&) {
            result->error = QStringLiteral("The decoder stopped while processing the recording.");
        }
    });
    job_->setParent(this);
    connect(job_, &QThread::finished, this, [this, result, profile] {
        job_->deleteLater();
        job_ = nullptr;
        resultFolder_ = result->folder;
        progress_->setRange(0, 1000);
        progress_->setValue(result->sourceFrames ? int(1000.0 * result->read / result->sourceFrames) : 0);
        QString message = result->error;
        if (message.isEmpty()) {
            if (result->cancelled) message = QStringLiteral("Stopped. ");
            else if (!result->files && !result->imageFiles) message = QStringLiteral("No products decoded. Check the selected satellite and CADU format. ");
            else if (!result->imageFiles && !result->folder.isEmpty() && exportMode_->currentIndex() == 0 && exportMode_->count() > 1)
                message = QStringLiteral("xRIT extracted. No images decoded. ");
            else message = QStringLiteral("Finished. ");
        } else if (!resultFolder_.isEmpty()) message += QLatin1Char(' ');
        if (!resultFolder_.isEmpty()) message += summary(*result, profile);
        status_->setText(message);
        const QLocale locale;
        for (const auto& [ids, c] : result->channels) {
            const int row = channels_->rowCount();
            channels_->insertRow(row);
            const QStringList fields{QString::number(ids.first), QString::number(ids.second),
                locale.toString(c.frames), locale.toString(c.missing), locale.toString(c.otherJumps)};
            for (int i = 0; i < fields.size(); ++i) channels_->setItem(row, i, new QTableWidgetItem(fields[i]));
        }
        setBusy(false);
    });
    job_->start();
}
