// The Settings page: ground station, output folder, station log, attribution.
#include "mainwindow.h"
#include "mainwindow_common.h"
#include <QHostAddress>
#include <QMessageBox>
#include <QProcess>
#include <nadir/core/I18n.h>

QWidget* MainWindow::makeSettingsPage() {
    auto* page = new QWidget;
    auto* root = new QVBoxLayout(page);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(10);

    root->addWidget(nadirstation::ui::pageHeader(nadir::tr_("Settings"),
        nadir::tr_("Receiver, ground station, output folder and station log")));

    auto* content = new QHBoxLayout;
    content->setSpacing(14);
    root->addLayout(content, 1);

    auto* left = new QWidget;
    auto* leftLayout = new QVBoxLayout(left);

    // Interface language. Every visible string comes from lang/<code>.json, so adding a language is
    // a file next to the executable and switching reloads it in place -- no restart, no rebuild
    // (docs/LANGUAGES.md).
    {
        auto language = nadirstation::ui::card(nadir::tr_("Language"));
        auto* row = new QWidget;
        nadirstation::ui::Form form(row);
        auto* combo = new QComboBox;
        combo->setObjectName(QStringLiteral("LanguageSelector"));
        for (const auto& entry : nadir::I18n::instance().available())
            combo->addItem(entry.second, entry.first);   // the language names stay in their own language
        const int current = combo->findData(nadir::I18n::instance().language());
        if (current >= 0) combo->setCurrentIndex(current);
        connect(combo, &QComboBox::currentIndexChanged, this, [this, combo](int index) {
            const auto code = combo->itemData(index).toString();
            if (code.isEmpty() || code == nadir::I18n::instance().language()) return;
            QSettings(QStringLiteral("AGcov"), QStringLiteral("NadirStation"))
                .setValue(QStringLiteral("ui/language"), code);
            // Every page is built with its text already translated, which is what keeps the strings
            // in the source and out of a reflection pass. The price is that a change takes effect on
            // the next start, so ask rather than leaving the window half in one language.
            QMessageBox box(this);
            box.setWindowTitle(nadir::tr_("Interface language"));
            box.setText(nadir::tr_("The interface language changes when NADIR Station restarts."));
            auto* restart = box.addButton(nadir::tr_("Restart now"), QMessageBox::AcceptRole);
            box.addButton(nadir::tr_("Later"), QMessageBox::RejectRole);
            box.exec();
            if (box.clickedButton() == restart) {
                QProcess::startDetached(QCoreApplication::applicationFilePath(), QCoreApplication::arguments().mid(1));
                QCoreApplication::quit();
            }
        });
        form.row(nadir::tr_("Interface language"), combo);
        auto* note = new QLabel(QStringLiteral("Text lives in lang/*.json; edit the file, or add a translation, and the interface follows."));
        note->setObjectName(QStringLiteral("Note"));
        note->setWordWrap(true);
        language.body->addWidget(row);
        language.body->addWidget(note);
        leftLayout->addWidget(language.frame);
    }

    // The receive chain. This describes the receiver rather than reporting from it, which is why
    // it is here and not under the waterfall: on the processing page it competed for the same
    // vertical space and pushed the status badge against the spectrum.
    {
        auto* chainFrame = new QFrame;
        chainFrame->setObjectName(QStringLiteral("Card"));
        auto* chainLayout = new QVBoxLayout(chainFrame);
        chainLayout->setContentsMargins(14, 12, 14, 12);
        chainLayout->setSpacing(6);
        auto* chainTitle = new QLabel(nadir::tr_("Receive chain"));
        chainTitle->setObjectName(QStringLiteral("CardTitle"));
        chainLayout->addWidget(chainTitle);
        // The text is filled in by applySatelliteSelection, so it follows the chosen spacecraft.
        chainHint_ = new QLabel;
        chainHint_->setWordWrap(true);
        chainHint_->setObjectName(QStringLiteral("Note"));
        chainHint_->setText(nadir::tr_("Select a satellite to show its receive chain."));
        chainLayout->addWidget(chainHint_);
        leftLayout->addWidget(chainFrame);
    }

    {
        auto connection = nadirstation::ui::card(nadir::tr_("PlutoSDR network"));
        auto* row = new QWidget;
        nadirstation::ui::Form form(row);
        auto* fields = new QWidget;
        auto* fieldLayout = new QHBoxLayout(fields);
        fieldLayout->setContentsMargins(0, 0, 0, 0);
        auto* addressEdit = new QLineEdit(plutoIp_);
        addressEdit->setObjectName(QStringLiteral("PlutoIpAddress"));
        addressEdit->setPlaceholderText(QStringLiteral(NADIRSTATION_DEFAULT_PLUTO_IP));
        auto* applyAddress = new QPushButton(nadir::tr_("Apply"));
        fieldLayout->addWidget(addressEdit, 1);
        fieldLayout->addWidget(applyAddress);
        form.row(nadir::tr_("Pluto IP address"), fields);
        connection.body->addWidget(row);
        const auto saveAddress = [this, addressEdit] {
            const QString text = addressEdit->text().trimmed();
            QHostAddress address;
            if (!address.setAddress(text)) {
                statusBar()->showMessage(nadir::tr_("Enter a valid IPv4 or IPv6 address."), 8000);
                addressEdit->setFocus();
                return;
            }
            plutoIp_ = address.toString();
            addressEdit->setText(plutoIp_);
            QSettings(QStringLiteral("AGcov"), QStringLiteral("NadirStation"))
                .setValue(QStringLiteral("pluto/ip"), plutoIp_);
            statusBar()->showMessage(nadir::tr_("Pluto IP saved. It applies the next time Pluto IP reception starts."), 7000);
        };
        connect(applyAddress, &QPushButton::clicked, this, saveAddress);
        connect(addressEdit, &QLineEdit::returnPressed, this, saveAddress);
        leftLayout->addWidget(connection.frame);
    }

    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(12);
    // Ground station for the Passes page (orbit prediction). Saved as it is edited; the passes are
    // recomputed in the background, so typing here never waits for the prediction.
    {
        QSettings s(QStringLiteral("AGcov"), QStringLiteral("NadirStation"));
        auto* stationFrame = new QFrame;
        stationFrame->setObjectName(QStringLiteral("Card"));
        auto* sl = new QVBoxLayout(stationFrame);
        sl->setContentsMargins(14, 12, 14, 12);
        auto* stTitle = new QLabel(nadir::tr_("Ground station location"));
        stTitle->setObjectName(QStringLiteral("CardTitle"));
        sl->addWidget(stTitle);
        auto* grid = new QGridLayout;
        auto makeSpin = [&](double lo, double hi, int decimals, const QString& suffix, const QString& key, double def) {
            auto* sp = new QDoubleSpinBox;
            sp->setRange(lo, hi);
            sp->setDecimals(decimals);
            sp->setSuffix(suffix);
            sp->setKeyboardTracking(false);
            sp->setValue(s.value(key, def).toDouble());
            return sp;
        };
        stationLat_ = makeSpin(-90.0, 90.0, 6, QStringLiteral("°"), nadir::tr_("station/latDeg"), 0.0);
        stationLon_ = makeSpin(-180.0, 180.0, 6, QStringLiteral("°"), nadir::tr_("station/lonDeg"), 0.0);
        stationAlt_ = makeSpin(-500.0, 9000.0, 0, QStringLiteral(" m"), nadir::tr_("station/altM"), 0.0);
        stationHorizon_ = makeSpin(0.0, 30.0, 1, QStringLiteral("°"), nadir::tr_("station/horizonDeg"), 0.0);
        stationLat_->setToolTip(nadir::tr_("Latitude in decimal degrees, north positive, south negative"));
        stationLon_->setToolTip(nadir::tr_("Longitude in decimal degrees, east positive, west negative"));
        stationAlt_->setToolTip(nadir::tr_("Altitude above sea level (metres)"));
        stationHorizon_->setToolTip(nadir::tr_("Horizon: a satellite counts as visible only above this elevation (raise it if the view is obstructed)"));
        grid->addWidget(new QLabel(nadir::tr_("Latitude")), 0, 0);
        grid->addWidget(stationLat_, 0, 1);
        grid->addWidget(new QLabel(nadir::tr_("Longitude")), 0, 2);
        grid->addWidget(stationLon_, 0, 3);
        grid->addWidget(new QLabel(nadir::tr_("Altitude")), 1, 0);
        grid->addWidget(stationAlt_, 1, 1);
        grid->addWidget(new QLabel(nadir::tr_("Horizon")), 1, 2);
        grid->addWidget(stationHorizon_, 1, 3);
        grid->setColumnStretch(1, 1);
        grid->setColumnStretch(3, 1);
        sl->addLayout(grid);
        auto* stHint = new QLabel(s.value(QStringLiteral("station/set"), false).toBool()
            ? nadir::tr_("Used for orbit prediction on the Passes page. Changes are saved automatically and passes are recalculated in the background.")
            : nadir::tr_("Not set yet: enter latitude and longitude and the Passes page can calculate passes. Changes are saved automatically."));
        stHint->setWordWrap(true);
        stHint->setObjectName(QStringLiteral("Note"));
        sl->addWidget(stHint);
        auto applyStation = [this, stHint] {
            QSettings st(QStringLiteral("AGcov"), QStringLiteral("NadirStation"));
            st.setValue(nadir::tr_("station/latDeg"), stationLat_->value());
            st.setValue(nadir::tr_("station/lonDeg"), stationLon_->value());
            st.setValue(nadir::tr_("station/altM"), stationAlt_->value());
            st.setValue(nadir::tr_("station/horizonDeg"), stationHorizon_->value());
            st.setValue(QStringLiteral("station/set"), true);
            stHint->setText(nadir::tr_("Used for orbit prediction on the Passes page. Changes are saved automatically and passes are recalculated in the background."));
            if (passPage_)
                passPage_->setStation(stationLat_->value(), stationLon_->value(), stationAlt_->value(), stationHorizon_->value());
        };
        for (QDoubleSpinBox* sp : {stationLat_, stationLon_, stationAlt_, stationHorizon_})
            connect(sp, qOverload<double>(&QDoubleSpinBox::valueChanged), this, applyStation);
        leftLayout->addWidget(stationFrame);
    }
    auto* outputFrame = new QFrame;
    outputFrame->setObjectName(QStringLiteral("Card"));
    auto* outputLayout = new QVBoxLayout(outputFrame);
    outputLayout->setContentsMargins(14, 12, 14, 12);
    auto* outputTitle = new QLabel(nadir::tr_("Observation output"));
    outputTitle->setObjectName(QStringLiteral("CardTitle"));
    outputLayout->addWidget(outputTitle);
    auto* pathRow = new QHBoxLayout;
    outputPathEdit_ = new QLineEdit(outputRootPath_);
    outputPathEdit_->setPlaceholderText(nadir::tr_("Choose the folder for observation products"));
    auto* browseButton = new QPushButton(nadir::tr_("Browse…"));
    auto* applyButton = new QPushButton(nadir::tr_("Apply path"));
    auto* openFolderButton = new QPushButton(nadir::tr_("Open folder"));
    pathRow->addWidget(outputPathEdit_, 1);
    pathRow->addWidget(browseButton);
    pathRow->addWidget(applyButton);
    pathRow->addWidget(openFolderButton);
    outputLayout->addLayout(pathRow);
    auto* pathHint = new QLabel(nadir::tr_("A new path applies from the next observation; existing observation files are not moved."));
    pathHint->setObjectName(QStringLiteral("Note"));
    outputLayout->addWidget(pathHint);
    auto* exportFrames = new QCheckBox(nadir::tr_("Save decoded frames (CADU or native format)"));
    exportFrames->setChecked(QSettings(QStringLiteral("AGcov"), QStringLiteral("NadirStation"))
                                 .value(nadir::tr_("record/decodedFrames"), false).toBool());
    exportFrames->setToolTip(nadir::tr_("Writes frame files for the next decode session, alongside observation products."));
    connect(exportFrames, &QCheckBox::toggled, this, [](bool enabled) {
        QSettings(QStringLiteral("AGcov"), QStringLiteral("NadirStation")).setValue(QStringLiteral("record/decodedFrames"), enabled);
    });
    outputLayout->addWidget(exportFrames);
    // 3x3 median filter on the finished images. Not remembered: it is on again at every start.
    auto* medianCheck = new QCheckBox(nadir::tr_("Apply a 3×3 median filter when building images"));
    medianCheck->setChecked(true);
    applyMedianPolicy();
    outputLayout->addWidget(medianCheck);
    auto* medianHint = new QLabel(nadir::tr_("Suppresses isolated noise pixels and slightly smooths fine texture. On by default at every start; GK-2A never gets the median filter. When off, new products keep the decoded pixels; existing files are unchanged."));
    medianHint->setWordWrap(true);
    medianHint->setObjectName(QStringLiteral("Note"));
    outputLayout->addWidget(medianHint);
    connect(medianCheck, &QCheckBox::toggled, this, [this](bool on) {
        medianUser_ = on;
        applyMedianPolicy();
        statusBar()->showMessage(on ? nadir::tr_("Median filter: on (from the next product)")
                                    : nadir::tr_("Median filter: off (from the next product, this run only)"), 7000);
    });
    leftLayout->addWidget(outputFrame);

    auto* logFrame = new QFrame;
    logFrame->setObjectName(QStringLiteral("Card"));
    auto* logLayout = new QVBoxLayout(logFrame);
    logLayout->setContentsMargins(12, 10, 12, 12);
    auto* logHeader = new QHBoxLayout;
    auto* logTitle = new QLabel(nadir::tr_("Station log"));
    logTitle->setObjectName(QStringLiteral("CardTitle"));
    auto* logPolicy = new QLabel(nadir::tr_("Refreshes automatically · trimmed beyond 30 MB"));
    logPolicy->setObjectName(QStringLiteral("Note"));
    logHeader->addWidget(logTitle);
    logHeader->addStretch();
    logHeader->addWidget(logPolicy);
    logLayout->addLayout(logHeader);
    logViewer_ = new QPlainTextEdit;
    logViewer_->setReadOnly(true);
    logViewer_->setMaximumBlockCount(5000);
    logViewer_->setObjectName(QStringLiteral("LogView"));
    logLayout->addWidget(logViewer_, 1);
    logViewer_->setMinimumHeight(260);
    leftLayout->addWidget(logFrame);
    // Data attribution. This is not a courtesy note: GK-2A LRIT is KMA's data, redistributed
    // under their terms, and the decryption keys are published by them as well. A reader of this
    // station should be able to see whose data they are looking at without reading the source.
    {
        auto* creditFrame = new QFrame;
        creditFrame->setObjectName(QStringLiteral("Card"));
        auto* creditLayout = new QVBoxLayout(creditFrame);
        creditLayout->setContentsMargins(14, 12, 14, 12);
        creditLayout->setSpacing(6);
        auto* creditTitle = new QLabel(nadir::tr_("Attribution & disclaimer"));
        creditTitle->setObjectName(QStringLiteral("CardTitle"));
        creditLayout->addWidget(creditTitle);
        // Rich text so the three parts read as sections. Kept in step with THIRD_PARTY_NOTICES.md:
        // what is someone else's data, what is someone else's code,
        // and what this station does not promise.
        auto* creditBody = new QLabel(QStringLiteral(
            "<p style='margin:0 0 4px 0;color:#d6d8db;'><b>Data attribution</b></p>"
            "<p style='margin:0 0 8px 0;'>"
            "FY-2G / FY-2H data belong to the CMA National Satellite Meteorological Center.<br>"
            "GK-2A LRIT imagery and ADD products belong to the Korea Meteorological Administration (KMA) and are subject to its terms. "
            "Place your own decryption keys in resources/gk2a/.<br>"
            "Roshydromet operates the ELEKTRO-L satellites that supply GGAK telemetry.<br>"
            "The nowcast uses KMA GK-2A AMI L1B data from NOAA Open Data for training and evaluation.<br>"
            "Boundaries use public-domain Natural Earth data with its China point of view.</p>"
            "<p style='margin:0 0 4px 0;color:#d6d8db;'><b>Third-party code and assets</b></p>"
            "<p style='margin:0 0 8px 0;'>"
            "GGAK SKIF/SKL channel tables and conversion coefficients come from publicly documented reverse engineering.<br>"
            "The FY-2 false-colour lookup table comes from eswnl/FY-2x_CLUT.<br>"
            "Orbit prediction uses dnwrnr/sgp4 (Apache-2.0). The interface uses Qt 6 (LGPL-3.0).<br>"
            "NADIR Station is available under AGPL-3.0. See LICENSE and THIRD_PARTY_NOTICES.md.</p>"
            "<p style='margin:0 0 4px 0;color:#d6d8db;'><b>Disclaimer</b></p>"
            "<p style='margin:0;'>"
            "NADIR Station is an independent application for amateur reception and research.<br>"
            "Its products may contain decoding, navigation or calibration errors. Use official products for operational decisions.<br>"
            "The experimental nowcast extrapolates existing cloud motion. Accuracy declines with lead time and new convection is outside the model. "
            "Use official forecasts and alerts for safety decisions.<br>"
            "The software is provided as is under the terms of its licence.<br>"
            "The app processes observations locally. Network features connect to a configured SDR or fetch orbit updates.</p>"));
        creditBody->setTextFormat(Qt::RichText);
        creditBody->setWordWrap(true);
        creditBody->setObjectName(QStringLiteral("Note"));
        creditLayout->addWidget(creditBody);
        leftLayout->addWidget(creditFrame);
    }
    // The attribution card grew into three sections; on a short window the column scrolls rather
    // than squeezing the cards below it.
    auto* leftScroll = new QScrollArea;
    leftScroll->setWidget(left);
    leftScroll->setWidgetResizable(true);
    leftScroll->setFrameShape(QFrame::NoFrame);
    leftScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    leftScroll->setObjectName(QStringLiteral("PanelScroll"));
    leftScroll->viewport()->setAutoFillBackground(false);
    left->setAutoFillBackground(false);
    content->addWidget(leftScroll, 7);

    auto* right = new QWidget;
    right->setMaximumWidth(370);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(12);
    auto makeStatusCard = [&](const QString& title, QLabel*& value, const QString& initial) {
        auto* frame = new QFrame;
        frame->setObjectName(QStringLiteral("Card"));
        auto* layout = new QVBoxLayout(frame);
        layout->setContentsMargins(14, 11, 14, 12);
        auto* caption = new QLabel(title);
        caption->setObjectName(QStringLiteral("ReadoutCaption"));
        value = new QLabel(initial);
        value->setWordWrap(true);
        value->setObjectName(QStringLiteral("CardTitle"));
        layout->addWidget(caption);
        layout->addWidget(value);
        rightLayout->addWidget(frame);
    };
    makeStatusCard(nadir::tr_("Local time"), localTimeLabel_, QStringLiteral("—"));
    makeStatusCard(nadir::tr_("UTC"), utcTimeLabel_, QStringLiteral("—"));
    makeStatusCard(nadir::tr_("Receiver / decoder"), stationSettingsStatus_, nadir::tr_("Ready"));
    makeStatusCard(nadir::tr_("Satellite"), satelliteSettingsStatus_, nadir::tr_("Not selected"));
    makeStatusCard(nadir::tr_("Calibration-2"), calibrationSettingsStatus_, nadir::tr_("Waiting for calibration data"));
    makeStatusCard(nadir::tr_("Output storage"), storageSettingsStatus_, QStringLiteral("—"));

    auto* about = new QLabel(QStringLiteral(
        "© AGcov (BI2QYN)\nAll rights reserved\nDeveloper: AGcov (BI2QYN)\n\n"
        "FY-2 S-VISSR satellite ground station\nReceive · Decode · Calibrate · Image · Regional products"));
    about->setAlignment(Qt::AlignCenter);
    about->setWordWrap(true);
    about->setObjectName(QStringLiteral("Note"));
    rightLayout->addStretch(1);
    rightLayout->addWidget(about);
    content->addWidget(right, 3);

    connect(browseButton, &QPushButton::clicked, this, [this] {
        const QString chosen = QFileDialog::getExistingDirectory(this, nadir::tr_("Choose the folder for observation products"),
            outputPathEdit_->text().trimmed());
        if (!chosen.isEmpty()) outputPathEdit_->setText(QDir::toNativeSeparators(chosen));
    });
    connect(applyButton, &QPushButton::clicked, this, [this] {
        const QString path = QDir::cleanPath(QDir::fromNativeSeparators(outputPathEdit_->text().trimmed()));
        if (path.isEmpty() || !QDir().mkpath(path)) {
            QMessageBox::warning(this, nadir::tr_("Invalid output folder"), nadir::tr_("Cannot create or access the chosen folder; check the path and permissions."));
            return;
        }
        outputRootPath_ = QFileInfo(path).absoluteFilePath();
        outputPathEdit_->setText(QDir::toNativeSeparators(outputRootPath_));
        QSettings settings(QStringLiteral("AGcov"), QStringLiteral("NadirStation"));
        settings.setValue(nadir::tr_("paths/outputRoot"), outputRootPath_);
        NadirStationDecoder* decoder = decoder_.get();
        const QString appliedPath = outputRootPath_;
        QMetaObject::invokeMethod(decoder, [decoder, appliedPath] { decoder->setOutputRoot(appliedPath); }, Qt::QueuedConnection);
        statusBar()->showMessage(nadir::tr_("Output folder updated: the new folder is used from the next observation."), 7000);
        if (globePage_) globePage_->setDataRoot(outputRootPath_);
        if (spaceWeatherPage_) spaceWeatherPage_->setDataRoot(outputRootPath_);
    });
    connect(openFolderButton, &QPushButton::clicked, this, [this] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(outputRootPath_));
    });

    settingsRefreshTimer_ = new QTimer(this);
    settingsRefreshTimer_->setInterval(1000);
    connect(settingsRefreshTimer_, &QTimer::timeout, this, [this] {
        const QDateTime now = QDateTime::currentDateTime();
        localTimeLabel_->setText(now.toString(nadir::tr_("yyyy-MM-dd  HH:mm:ss")));
        utcTimeLabel_->setText(now.toUTC().toString(nadir::tr_("yyyy-MM-dd  HH:mm:ss 'UTC'")));
        const bool receiving = (receiver_ && receiver_->isRunning()) || (wavReceiver_ && wavReceiver_->isRunning()) ||
                               (rtlReceiver_ && rtlReceiver_->isRunning()) || (hackrfReceiver_ && hackrfReceiver_->isRunning());
        const bool decoding = decoder_ && decoder_->enabled();
        stationSettingsStatus_->setText(QStringLiteral("RX %1   ·   Decode %2\n%3")
            .arg(receiving ? nadir::tr_("RUNNING") : nadir::tr_("IDLE"),
                 decoding ? QStringLiteral("ON") : nadir::tr_("OFF"),
                 connLabel_ ? connLabel_->text() : nadir::tr_("Pluto status unavailable")));
        satelliteSettingsStatus_->setText(satelliteSelector_ && satelliteSelector_->currentIndex() > 0
            ? satelliteSelector_->currentText() : nadir::tr_("Select a target satellite"));

        QString calibration = nadir::tr_("No observation yet");
        QDir outputDir(outputRootPath_);
        const QFileInfoList sessions = outputDir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time);
        for (const QFileInfo& session : sessions) {
            QDir sessionDir(session.absoluteFilePath());
            QString manifestPath = sessionDir.filePath(QStringLiteral("FY2_Observation.json"));
            if (!QFileInfo::exists(manifestPath)) manifestPath = sessionDir.filePath(QStringLiteral("MGAS_Observation.json"));
            QFile manifest(manifestPath);
            if (!manifest.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
            const QJsonObject root = QJsonDocument::fromJson(manifest.readAll()).object();
            manifest.close();
            const QJsonObject cal = root.value(QStringLiteral("radiometric_calibration")).toObject();
            if (cal.isEmpty()) continue;
            const int received = cal.value(QStringLiteral("groups_received")).toInt();
            const int expected = cal.value(QStringLiteral("groups_expected")).toInt(25);
            calibration = cal.value(QStringLiteral("ready")).toBool()
                ? nadir::tr_("Ready · %1/%2 groups").arg(received).arg(expected)
                : nadir::tr_("Collecting · %1/%2 groups").arg(received).arg(expected);
            break;
        }
        calibrationSettingsStatus_->setText(calibration);

        const QStorageInfo storage(outputRootPath_);
        storageSettingsStatus_->setText(storage.isValid() && storage.isReady()
            ? QStringLiteral("%1 available\n%2")
                .arg(QLocale().formattedDataSize(storage.bytesAvailable()),
                     QDir::toNativeSeparators(outputRootPath_))
            : QStringLiteral("Storage status unavailable\n%1").arg(QDir::toNativeSeparators(outputRootPath_)));

        const QString logPath = nadirstation::log::path();
        const QFileInfo logInfo(logPath);
        if (logInfo.exists() && logInfo.size() != displayedLogSize_) {
            QFile logFile(logPath);
            if (logFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
                constexpr qint64 tailBytes = 768 * 1024;
                const qint64 size = logFile.size();
                logFile.seek(qMax<qint64>(0, size - tailBytes));
                const QString text = QString::fromUtf8(logFile.readAll());
                logFile.close();
                logViewer_->setPlainText(text);
                QTextCursor cursor = logViewer_->textCursor();
                cursor.movePosition(QTextCursor::End);
                logViewer_->setTextCursor(cursor);
                displayedLogSize_ = size;
            }
        }
    });
    settingsRefreshTimer_->start();
    return page;
}
