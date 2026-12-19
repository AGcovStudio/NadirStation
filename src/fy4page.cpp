#include "fy4page.h"
#include "uikit.h"
#include <QDesktopServices>
#include <QFontDatabase>
#include <QHeaderView>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTableWidget>
#include <QUrl>

using nadirstation::fy4hrit::Snapshot;

namespace {
QTableWidget* table(const QStringList& headers) {
    auto* t = new QTableWidget(0, headers.size());
    t->setHorizontalHeaderLabels(headers);
    t->verticalHeader()->setVisible(false);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->horizontalHeader()->setStretchLastSection(true);
    t->setAlternatingRowColors(true);
    return t;
}
void setCell(QTableWidget* t, int r, int c, const QString& v, bool right = false) {
    auto* it = t->item(r, c);
    if (!it) { it = new QTableWidgetItem; t->setItem(r, c, it); }
    if (it->text() != v) it->setText(v);
    if (right) it->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
}
QString n(quint64 v) { return QLocale::c().toString(qulonglong(v)); }
QString pct(quint64 a, quint64 b) { return b ? QString::number(100.0 * double(a) / double(b), 'f', 1) + QStringLiteral(" %") : QStringLiteral("—"); }
}  // namespace

Fy4HritPage::Fy4HritPage(QWidget* parent) : QWidget(parent) {
    using namespace nadirstation::ui;
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(8);

    // ---- link and counters
    auto top = card(QStringLiteral("FY-4 HRIT · DVB-S2 receiver"), nullptr,
                    QStringLiteral("FY-4C 8PSK 3/4 · FY-4B HRIT-II QPSK 8/9 · normal frames · no pilots · single TS"));
    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(18);
    grid->setVerticalSpacing(4);
    int col = 0;
    const auto field = [&](const QString& name, QLabel*& value) {
        grid->addWidget(label(name, "FieldLabel"), 0, col);
        value = label(QStringLiteral("—"), "ReadoutValue");
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        grid->addWidget(value, 1, col++);
    };
    field(QStringLiteral("Lock"), lock_);
    field(QStringLiteral("MODCOD"), modcod_);
    field(QStringLiteral("Es/N0 header / payload"), snr_);
    field(QStringLiteral("Carrier offset"), carrier_);
    field(QStringLiteral("Frames"), frames_);
    field(QStringLiteral("Decoded (direct · mean · EM · null / structure prior)"), rescue_);
    field(QStringLiteral("TS packets"), ts_);
    field(QStringLiteral("MPE / IP"), mpe_);
    grid->setColumnStretch(col, 1);
    top.body->addLayout(grid);
    verdict_ = label(QStringLiteral("Encryption: no data yet"), "CardHint");
    verdict_->setWordWrap(true);
    verdict_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    top.body->addWidget(verdict_);
    auto* folderRow = new QHBoxLayout;
    folder_ = label(QString(), "CardHint");
    folder_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* open = new QPushButton(QStringLiteral("Open output folder"));
    connect(open, &QPushButton::clicked, this, [this] {
        if (!last_.sessionDir.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(last_.sessionDir));
    });
    folderRow->addWidget(folder_, 1);
    folderRow->addWidget(open);
    top.body->addLayout(folderRow);
    root->addWidget(top.frame);

    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);

    // ---- PIDs | PSI
    auto* mid = new QSplitter(Qt::Horizontal);
    auto pidCard = card(QStringLiteral("PIDs"), nullptr, QStringLiteral("packets · transport_scrambling_control 00 / 01 / 10 / 11"));
    pids_ = table({QStringLiteral("PID"), QStringLiteral("Role"), QStringLiteral("Packets"), QStringLiteral("TSC 00"),
                   QStringLiteral("01"), QStringLiteral("10"), QStringLiteral("11")});
    pidCard.body->addWidget(pids_);
    mid->addWidget(pidCard.frame);
    auto psiCard = card(QStringLiteral("PSI and MPE"), nullptr, QStringLiteral("as decoded from the stream"));
    psi_ = new QPlainTextEdit;
    psi_->setReadOnly(true);
    psi_->setFont(mono);
    psi_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    psiCard.body->addWidget(psi_);
    mid->addWidget(psiCard.frame);
    mid->setStretchFactor(0, 1);
    mid->setStretchFactor(1, 1);

    // ---- flows
    auto flowCard = card(QStringLiteral("IP flows (MPE)"), nullptr,
                         QStringLiteral("payload byte entropy: close to 8 bit/byte = encrypted or compressed"));
    flows_ = table({QStringLiteral("Flow"), QStringLiteral("Packets"), QStringLiteral("Payload bytes"),
                    QStringLiteral("Entropy (bit/byte)"), QStringLiteral("Hint")});
    flowCard.body->addWidget(flows_);

    // ---- recent packets + hex
    pause_ = new QPushButton(QStringLiteral("Pause list"));
    pause_->setCheckable(true);
    connect(pause_, &QPushButton::toggled, this, [this](bool on) {
        paused_ = on;
        pause_->setText(on ? QStringLiteral("Resume list") : QStringLiteral("Pause list"));
        if (!on) present();
    });
    auto pktCard = card(QStringLiteral("Latest packets"), pause_, QStringLiteral("non-null TS packets, newest first; select one for its bytes"));
    auto* pk = new QSplitter(Qt::Horizontal);
    packets_ = table({QStringLiteral("UTC"), QStringLiteral("Frame"), QStringLiteral("PID"), QStringLiteral("CC"),
                      QStringLiteral("TSC"), QStringLiteral("PUSI"), QStringLiteral("First bytes")});
    connect(packets_, &QTableWidget::currentCellChanged, this, [this](int row, int, int, int) { showPacket(row); });
    hex_ = new QPlainTextEdit;
    hex_->setReadOnly(true);
    hex_->setFont(mono);
    hex_->setPlaceholderText(QStringLiteral("Select a packet"));
    pk->addWidget(packets_);
    pk->addWidget(hex_);
    pk->setStretchFactor(0, 3);
    pk->setStretchFactor(1, 2);
    pktCard.body->addWidget(pk);

    auto* vs = new QSplitter(Qt::Vertical);
    vs->addWidget(mid);
    vs->addWidget(flowCard.frame);
    vs->addWidget(pktCard.frame);
    vs->setStretchFactor(0, 3);
    vs->setStretchFactor(1, 2);
    vs->setStretchFactor(2, 4);
    root->addWidget(vs, 1);
}

void Fy4HritPage::setSnapshot(const Snapshot& s) {
    last_ = s;
    have_ = true;
    if (active_) present();
}

void Fy4HritPage::present() {
    const Snapshot& s = last_;
    lock_->setText(!s.configured ? QStringLiteral("not running") : s.locked ? QStringLiteral("locked · %1").arg(s.lockMeasure, 0, 'f', 2)
                                                                            : QStringLiteral("searching"));
    modcod_->setText(s.modcod < 0 ? QStringLiteral("—")
                     : s.modcod == (14 << 2) ? QStringLiteral("%1 · 8PSK 3/4 · normal · no pilots").arg(s.link)
                     : s.modcod == (10 << 2) ? QStringLiteral("%1 · QPSK 8/9 · normal · no pilots").arg(s.link)
                     : QStringLiteral("PLS 0x%1 (not supported)").arg(s.modcod, 2, 16, QLatin1Char('0')));
    snr_->setText(QStringLiteral("%1 / %2 dB").arg(s.esn0Header, 0, 'f', 1)
                  .arg(s.esn0Payload > 0 ? QString::number(s.esn0Payload, 'f', 1) : QStringLiteral("—")));
    carrier_->setText(QStringLiteral("%1 Hz").arg(s.carrierHz, 0, 'f', 0));
    frames_->setText(QStringLiteral("%1 · fill %2 · acq %3").arg(n(s.seen), n(s.fill), n(s.acquisition)));
    const quint64 tried = s.seen > s.fill + s.acquisition + s.dropped ? s.seen - s.fill - s.acquisition - s.dropped : 0;
    rescue_->setText(QStringLiteral("%1 (%2) · %3 · %4 · %5 · %6 · failed %7 · dropped %8")
                     .arg(n(s.decoded), pct(s.decoded, tried), n(s.direct), n(s.meanPrior), n(s.emPrior), n(s.nullPrior), n(s.failed), n(s.dropped)));
    ts_->setText(QStringLiteral("%1 · null %2 · CRC-8 errors %3").arg(n(s.tsPackets), n(s.nullPackets), n(s.crcErrors)));
    mpe_->setText(QStringLiteral("%1 datagrams · sections %2 (CRC errors %3)").arg(n(s.datagrams), n(s.sections), n(s.sectionCrcErrors)));
    folder_->setText(s.sessionDir.isEmpty() ? QString() : QStringLiteral("Output: %1").arg(s.sessionDir));

    // encryption verdict from what has been seen
    {
        quint64 dataPkts = 0, scrambledTs = 0;
        for (const auto& p : s.pids) {
            if (p.pid == 0x1FFF || p.pid == 0 || p.pid == 0x11) continue;
            dataPkts += p.packets;
            scrambledTs += p.tsc[1] + p.tsc[2] + p.tsc[3];
        }
        const quint64 mpeScr = s.mpePayloadScr[1] + s.mpePayloadScr[2] + s.mpePayloadScr[3];
        int randomFlows = 0, plainFlows = 0;
        for (const auto& f : s.flows) {
            if (f.bytes < 4096) continue;
            if (f.entropy > 7.95) ++randomFlows; else ++plainFlows;
        }
        QString v;
        if (scrambledTs > 0) v = QStringLiteral("Encrypted at the TS level: %1 of %2 packets have scrambling bits set (DVB conditional access).").arg(n(scrambledTs), n(dataPkts));
        else if (mpeScr > 0) v = QStringLiteral("MPE payload scrambling set on %1 sections: the IP payload is encrypted at the DVB layer.").arg(n(mpeScr));
        else if (s.datagrams == 0) v = QStringLiteral("No IP data yet. TS scrambling bits all 00 so far%1; the MPE payload is still unseen.")
                                       .arg(s.sdt.contains(QStringLiteral("free_CA_mode 0")) ? QStringLiteral(", and the SDT declares free_CA_mode 0") : QString());
        else if (randomFlows > 0 && plainFlows == 0) v = QStringLiteral("No DVB-level scrambling, but every IP flow with enough data looks random (entropy > 7.95): encrypted or compressed at the application layer.");
        else if (randomFlows > 0) v = QStringLiteral("No DVB-level scrambling; %1 flow(s) look random, %2 structured.").arg(randomFlows).arg(plainFlows);
        else v = QStringLiteral("No sign of encryption: no scrambling bits, and the IP payload is structured.");
        verdict_->setText(QStringLiteral("Encryption: ") + v);
    }

    // PIDs
    pids_->setRowCount(s.pids.size());
    for (int r = 0; r < s.pids.size(); ++r) {
        const auto& p = s.pids[r];
        setCell(pids_, r, 0, QStringLiteral("0x%1 (%2)").arg(p.pid, 4, 16, QLatin1Char('0')).arg(p.pid));
        setCell(pids_, r, 1, p.role);
        setCell(pids_, r, 2, n(p.packets), true);
        for (int i = 0; i < 4; ++i) setCell(pids_, r, 3 + i, p.pid == 0x1FFF ? QStringLiteral("—") : n(p.tsc[i]), true);
    }
    pids_->resizeColumnsToContents();

    // PSI / MPE text
    {
        QStringList t;
        t << QStringLiteral("PAT  %1").arg(s.pat.isEmpty() ? QStringLiteral("(not yet)") : s.pat)
          << QStringLiteral("PMT  %1").arg(s.pmt.isEmpty() ? QStringLiteral("(not yet)") : s.pmt)
          << QStringLiteral("SDT  %1").arg(s.sdt.isEmpty() ? QStringLiteral("(not yet)") : s.sdt)
          << QString()
          << QStringLiteral("MPE payload_scrambling_control 00/01/10/11: %1 / %2 / %3 / %4")
                 .arg(n(s.mpePayloadScr[0]), n(s.mpePayloadScr[1]), n(s.mpePayloadScr[2]), n(s.mpePayloadScr[3]))
          << QStringLiteral("MPE address_scrambling_control 00/01/10/11: %1 / %2 / %3 / %4")
                 .arg(n(s.mpeAddrScr[0]), n(s.mpeAddrScr[1]), n(s.mpeAddrScr[2]), n(s.mpeAddrScr[3]))
          << QStringLiteral("Table ids on data PIDs: %1").arg(s.tableIds.isEmpty() ? QStringLiteral("none yet") : s.tableIds.join(QStringLiteral(", ")))
          << QStringLiteral("MAC addresses: %1").arg(s.macs.isEmpty() ? QStringLiteral("none yet") : s.macs.join(QStringLiteral(", ")));
        if (s.link.startsWith(QStringLiteral("FY-4B"))) {
            // CCSDS layer inside the UDP datagrams, and the HRIT files it carries
            t << QString()
              << QStringLiteral("CADUs %1 · %2").arg(n(s.cadus), s.vcids.isEmpty() ? QStringLiteral("no VCID yet") : s.vcids.join(QStringLiteral(", ")))
              << QStringLiteral("Source packets (CRC-16 good) %1 · %2").arg(n(s.sourcePackets), s.apids.isEmpty() ? QStringLiteral("no APID yet") : s.apids.join(QStringLiteral(", ")))
              << QStringLiteral("HRIT files complete %1 · encrypted %2 · written (clear) %3 · lost to gaps %4")
                     .arg(n(s.hritFiles), n(s.keyFiles), n(s.clearFiles), n(s.partialFiles));
            if (s.fileRecovery) {
                t << QStringLiteral("Weak-frame recovery · BCH %1 · MPE CADUs %2").arg(n(s.bchRecoveredFrames), n(s.mpeCadusSaved))
                  << QStringLiteral("CADU gaps %1 · estimated missing %2 · other counter jumps %3")
                         .arg(n(s.caduGaps), n(s.missingCadus), n(s.caduCounterDiscontinuities));
            }
            for (const auto& l : s.hritLog) t << QStringLiteral("  ") + l;
        }
        const QString text = t.join(QLatin1Char('\n'));
        if (psi_->toPlainText() != text) psi_->setPlainText(text);
    }

    // flows
    flows_->setRowCount(s.flows.size());
    for (int r = 0; r < s.flows.size(); ++r) {
        const auto& f = s.flows[r];
        setCell(flows_, r, 0, f.flow);
        setCell(flows_, r, 1, n(f.packets), true);
        setCell(flows_, r, 2, n(f.bytes), true);
        setCell(flows_, r, 3, QString::number(f.entropy, 'f', 3), true);
        setCell(flows_, r, 4, f.hint);
    }

    // packets, newest first
    if (!paused_) {
        const int rows = int(s.recent.size());
        packets_->setRowCount(rows);
        for (int r = 0; r < rows; ++r) {
            const auto& p = s.recent[rows - 1 - r];
            setCell(packets_, r, 0, p.time);
            setCell(packets_, r, 1, n(p.frame), true);
            setCell(packets_, r, 2, QStringLiteral("0x%1").arg(p.pid, 4, 16, QLatin1Char('0')));
            setCell(packets_, r, 3, QString::number(p.cc), true);
            setCell(packets_, r, 4, QString::number(p.tsc), true);
            setCell(packets_, r, 5, p.pusi ? QStringLiteral("yes") : QString());
            setCell(packets_, r, 6, p.hex.left(3 * 24));
        }
    }
}

void Fy4HritPage::showPacket(int row) {
    const int rows = int(last_.recent.size());
    if (row < 0 || row >= rows) { hex_->clear(); return; }
    const auto& p = last_.recent[rows - 1 - row];
    const QStringList bytes = p.hex.split(QLatin1Char(' '));
    QStringList lines;
    lines << QStringLiteral("PID 0x%1  CC %2  TSC %3  PUSI %4  frame %5  %6 UTC")
                 .arg(p.pid, 4, 16, QLatin1Char('0')).arg(p.cc).arg(p.tsc).arg(p.pusi ? 1 : 0).arg(p.frame).arg(p.time);
    for (int i = 0; i < bytes.size(); i += 16) {
        QString hex, asc;
        for (int j = i; j < std::min<int>(i + 16, bytes.size()); ++j) {
            hex += bytes[j] + QLatin1Char(' ');
            const int v = bytes[j].toInt(nullptr, 16);
            asc += (v >= 32 && v < 127) ? QChar(v) : QChar('.');
        }
        lines << QStringLiteral("%1  %2 %3").arg(i, 4, 16, QLatin1Char('0')).arg(hex, -48).arg(asc);
    }
    hex_->setPlainText(lines.join(QLatin1Char('\n')));
}
