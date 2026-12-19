#include "ewaibpage.h"
#include "constellationwidget.h"
#include "snrtrend.h"
#include "uikit.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QHeaderView>
#include <QImage>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolTip>
#include <QUrl>
#include <algorithm>
#include <array>
#include <limits>

using namespace nadirstation::ewaib;

namespace {
QString db(float value) {
    return std::isfinite(value) ? QStringLiteral("%1 dB").arg(value, 0, 'f', 1) : QStringLiteral("—");
}

QString timestamp(const Product& product) {
    const QDateTime time = QDateTime::fromString(QString::fromStdString(product.timestamp), QStringLiteral("yyyyMMddHHmmss"));
    return time.isValid() ? time.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) : QStringLiteral("—");
}

QString packetType(PacketKind kind) {
    switch (kind) {
    case PacketKind::Header: return QStringLiteral("File header");
    case PacketKind::Data: return QStringLiteral("Data block");
    case PacketKind::End: return QStringLiteral("File end");
    case PacketKind::Other: return QStringLiteral("Other LoRa payload");
    }
    return {};
}

QTableWidget* makeTable(std::initializer_list<QString> headings) {
    auto* table = new QTableWidget(0, int(headings.size()));
    table->setHorizontalHeaderLabels(QStringList(headings));
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    return table;
}

void fillRow(QTableWidget* table, int row, std::initializer_list<QString> fields) {
    int col = 0;
    for (const auto& value : fields) {
        auto* item = table->item(row, col);
        if (!item) {
            item = new QTableWidgetItem;
            table->setItem(row, col, item);
        }
        item->setText(value);
        ++col;
    }
}

QString hexDump(std::span<const std::uint8_t> bytes) {
    QString out;
    const auto limit = std::min<std::size_t>(bytes.size(), 768);
    for (std::size_t i = 0; i < limit; i += 16) {
        out += QStringLiteral("%1  ").arg(i, 4, 16, QLatin1Char('0'));
        const auto line = bytes.subspan(i, std::min<std::size_t>(16, limit - i));
        const auto* raw = reinterpret_cast<const char*>(line.data());
        out += QString::fromLatin1(QByteArray(raw, qsizetype(line.size())).toHex(' ')).leftJustified(49);
        for (const auto c : line) out += QLatin1Char(c >= 32 && c < 127 ? char(c) : '.');
        out += QLatin1Char('\n');
    }
    if (limit < bytes.size()) out += QStringLiteral("… Open the archive for the complete file.");
    return out;
}
} // namespace

class EwaibGrid final : public QWidget {
public:
    EwaibGrid() { setMinimumHeight(155); setMouseTracking(true); }

    void setGrid(const Product& product) {
        values_ = product.values;
        image_ = QImage(int(product.columns), int(product.rows), QImage::Format_RGB32);
        const auto range = std::minmax_element(values_.begin(), values_.end());
        min_ = *range.first;
        max_ = *range.second;
        for (int y = 0; y < image_.height(); ++y)
            for (int x = 0; x < image_.width(); ++x)
                image_.setPixelColor(x, y, colour(double(values_[y * image_.width() + x] - min_) /
                                                  std::max(1u, max_ - min_)));
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        if (image_.isNull()) return;
        QPainter painter(this);
        painter.drawImage(plot(), image_);
        const QRect area = plot();
        QLinearGradient gradient(area.left(), 0, area.right(), 0);
        for (int i = 0; i <= 4; ++i) gradient.setColorAt(i / 4.0, colour(i / 4.0));
        painter.fillRect(QRect(area.left(), area.bottom() + 8, area.width(), 7), gradient);
        painter.setPen(palette().color(QPalette::WindowText));
        painter.drawText(QRect(area.left(), area.bottom() + 18, area.width(), 18), Qt::AlignLeft, QString::number(min_));
        painter.drawText(QRect(area.left(), area.bottom() + 18, area.width(), 18), Qt::AlignRight, QString::number(max_));
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        const QRect area = plot();
        if (image_.isNull() || !area.contains(event->position().toPoint())) return;
        const int x = (int(event->position().x()) - area.left()) * image_.width() / area.width();
        const int y = (int(event->position().y()) - area.top()) * image_.height() / area.height();
        QToolTip::showText(event->globalPosition().toPoint(),
            QStringLiteral("Row %1 · column %2 · raw value %3").arg(y + 1).arg(x + 1).arg(values_[y * image_.width() + x]),
            this, area);
    }

private:
    QRect plot() const {
        const QSize size = image_.size().scaled(std::max(1, width() - 8), std::max(1, height() - 42), Qt::KeepAspectRatio);
        return QRect((width() - size.width()) / 2, 2, size.width(), size.height());
    }
    static QColor colour(double fraction) {
        const std::array<QColor, 5> stops{{QColor(25, 35, 67), QColor(41, 73, 118), QColor(47, 130, 143),
                                         QColor(122, 171, 118), QColor(240, 213, 117)}};
        const double entry = std::clamp(fraction, 0.0, 1.0) * 4;
        const int i = std::min(3, int(entry));
        const auto a = stops[i], b = stops[i + 1];
        const double weight = entry - i;
        return QColor(qRound(a.red() + (b.red() - a.red()) * weight),
                      qRound(a.green() + (b.green() - a.green()) * weight),
                      qRound(a.blue() + (b.blue() - a.blue()) * weight));
    }

    QImage image_;
    std::vector<unsigned> values_;
    unsigned min_ = 0, max_ = 0;
};

EwaibPage::EwaibPage(QWidget* parent) : QWidget(parent) {
    using nadirstation::ui::card;
    using nadirstation::ui::pageHeader;
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->addWidget(pageHeader(QStringLiteral("FY-4A EWAIB"),
        QStringLiteral("1697.000 MHz · LoRa CSS SF9 · CRC-verified weather broadcast files")));
    auto* toolbar = new QHBoxLayout;
    status_ = new QLabel(QStringLiteral("Waiting for reception"));
    status_->setObjectName(QStringLiteral("Note"));
    auto* preset = new QPushButton(QStringLiteral("Select receiver preset"));
    openArchive_ = new QPushButton(QStringLiteral("Open archive"));
    openArchive_->setEnabled(false);
    toolbar->addWidget(status_, 1);
    toolbar->addWidget(preset);
    toolbar->addWidget(openArchive_);
    root->addLayout(toolbar);
    connect(preset, &QPushButton::clicked, this, [this] { if (selectPreset_) selectPreset_(); });
    connect(openArchive_, &QPushButton::clicked, this, [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(archive_)); });

    auto* content = new QSplitter(Qt::Horizontal);
    root->addWidget(content, 1);
    auto* tabs = new QTabWidget;
    content->addWidget(tabs);

    auto* productTab = new QSplitter(Qt::Vertical);
    productList_ = makeTable({QStringLiteral("Product"), QStringLiteral("Region"), QStringLiteral("Product time"),
        QStringLiteral("Bytes"), QStringLiteral("Receptions")});
    productTab->addWidget(productList_);
    auto details = card(QStringLiteral("Product preview"));
    productSummary_ = new QLabel(QStringLiteral("Waiting for a complete file"));
    productSummary_->setTextFormat(Qt::PlainText);
    productSummary_->setWordWrap(true);
    details.body->addWidget(productSummary_);
    grid_ = new EwaibGrid;
    grid_->hide();
    details.body->addWidget(grid_, 1);
    productDetail_ = new QPlainTextEdit;
    productDetail_->setReadOnly(true);
    productDetail_->hide();
    details.body->addWidget(productDetail_, 1);
    productTab->addWidget(details.frame);
    productTab->setStretchFactor(1, 1);
    productTab->setSizes({220, 430});
    tabs->addTab(productTab, QStringLiteral("Products"));

    auto* packetTab = new QSplitter(Qt::Vertical);
    packetList_ = makeTable({QStringLiteral("Offset (s)"), QStringLiteral("Type"), QStringLiteral("File ID"),
        QStringLiteral("Block / Count"), QStringLiteral("Preamble SNR")});
    packetTab->addWidget(packetList_);
    packetDetail_ = new QPlainTextEdit;
    packetDetail_->setReadOnly(true);
    packetDetail_->setPlaceholderText(QStringLiteral("Select a CRC-valid packet to inspect its fields and bytes."));
    packetTab->addWidget(packetDetail_);
    packetTab->setSizes({350, 220});
    tabs->addTab(packetTab, QStringLiteral("Packets"));
    connect(productList_, &QTableWidget::currentCellChanged, this, [this](int row, int, int, int) { showProduct(row); });
    connect(packetList_, &QTableWidget::currentCellChanged, this, [this](int row, int, int, int) { showPacket(row); });

    auto link = card(QStringLiteral("Receiver"));
    link.frame->setMinimumWidth(270);
    packetStats_ = new QLabel;
    fileStats_ = new QLabel;
    packetStats_->setWordWrap(true);
    fileStats_->setWordWrap(true);
    link.body->addWidget(packetStats_);
    link.body->addWidget(fileStats_);
    scope_ = new ConstellationWidget;
    scope_->setMinimumHeight(195);
    scope_->setTint(QColor(84, 191, 184));
    link.body->addWidget(scope_, 2);
    link.body->addWidget(new QLabel(QStringLiteral("Dechirped preamble SNR")));
    trend_ = new SnrTrend;
    link.body->addWidget(trend_, 1);
    content->addWidget(link.frame);
    content->setSizes({770, 320});
    content->setStretchFactor(0, 1);
    resetSession();
}

void EwaibPage::resetSession() {
    productList_->setRowCount(0);
    packetList_->setRowCount(0);
    files_.clear();
    packets_.clear();
    archive_.clear();
    openArchive_->setEnabled(false);
    status_->setText(QStringLiteral("Waiting for reception"));
    packetStats_->setText(QStringLiteral("0 CRC-valid packets"));
    fileStats_->setText(QStringLiteral("0 verified files"));
    scope_->setPoints({});
    scope_->setAnnotation(QStringLiteral("Dechirped constellation"), QStringLiteral("Waiting for a decoded preamble"));
    trend_->clear();
    lastTrend_ = -1.0;
    lastCarrier_ = false;
    showProduct(-1);
    showPacket(-1);
}

void EwaibPage::applyUpdate(const EwaibUpdatePtr& update) {
    const bool carrier = update->carrier;
    status_->setText(carrier ? QStringLiteral("Preamble locked · SNR %1 · offset %2 Hz")
        .arg(db(update->snr)).arg(update->carrierOffsetHz, 0, 'f', 0)
        : QStringLiteral("No current preamble · %1 s processed").arg(update->seconds, 0, 'f', 1));
    packetStats_->setText(QStringLiteral("%1 CRC-valid packets\n%2 valid headers · %3 failed payload CRC")
        .arg(update->goodPackets).arg(update->phyHeaders).arg(update->badCrc));
    fileStats_->setText(QStringLiteral("%1 verified receptions · %2 incomplete or failed")
        .arg(update->completeFiles).arg(update->badFiles));
    if (!update->archivePath.empty()) {
        archive_ = QString::fromStdString(update->archivePath);
        openArchive_->setEnabled(true);
    }
    if (carrier) {
        scope_->setPoints(update->points);
        scope_->setAnnotation(QStringLiteral("Dechirped constellation"), QStringLiteral("Preamble I/Q after carrier correction"));
    } else if (lastCarrier_) {
        scope_->setAnnotation(QStringLiteral("Dechirped constellation"), QStringLiteral("Last decoded preamble"));
    }
    if (update->seconds - lastTrend_ >= 0.5) {
        trend_->push(carrier ? update->snr : std::numeric_limits<float>::quiet_NaN());
        lastTrend_ = update->seconds;
    }
    lastCarrier_ = carrier;

    for (const auto& file : update->files) {
        if (const auto existing = std::find_if(files_.begin(), files_.end(), [&file](const File& current) {
                return current.name == file.name && current.checksum == file.checksum;
            }); existing != files_.end()) {
            ++existing->receptions;
            productList_->item(int(existing - files_.begin()), 4)->setText(QString::number(existing->receptions));
            continue;
        }
        if (files_.size() == 96) {
            const bool refresh = productList_->currentRow() == 0;
            {
                const QSignalBlocker blocker(productList_);
                files_.erase(files_.begin());
                productList_->removeRow(0);
            }
            if (refresh) showProduct(productList_->currentRow());
        }
        const auto product = inspectProduct(file);
        const int row = productList_->rowCount();
        files_.push_back(file);
        productList_->insertRow(row);
        fillRow(productList_, row, {product.type.empty() ? QString::fromStdString(file.name) : QString::fromStdString(product.type),
            QString::fromStdString(product.region), timestamp(product), QString::number(file.bytes.size()), QStringLiteral("1")});
        productList_->item(row, 0)->setToolTip(QString::fromStdString(file.name));
        if (productList_->currentRow() < 0) productList_->setCurrentCell(row, 0);
    }
    for (const auto& packet : update->packets) {
        if (packets_.size() == 256) {
            const bool refresh = packetList_->currentRow() == 0;
            {
                const QSignalBlocker blocker(packetList_);
                packets_.pop_front();
                packetList_->removeRow(0);
            }
            if (refresh) showPacket(packetList_->currentRow());
        }
        const int row = packetList_->rowCount();
        packets_.push_back(packet);
        packetList_->insertRow(row);
        fillRow(packetList_, row, {QString::number(packet.seconds, 'f', 3), packetType(packet.kind),
            QString::number(packet.fileId), packet.kind == PacketKind::Data ||
                packet.kind == PacketKind::End || !packet.fileName.empty()
                ? QString::number(packet.block) : QStringLiteral("—"), db(packet.snr)});
        if (packetList_->currentRow() < 0) packetList_->setCurrentCell(row, 0);
    }
}

void EwaibPage::showProduct(int row) {
    if (row < 0 || std::size_t(row) >= files_.size()) {
        productSummary_->setText(QStringLiteral("Waiting for a complete file"));
        grid_->hide();
        productDetail_->hide();
        return;
    }
    const auto& file = files_[row];
    const auto product = inspectProduct(file);
    QString summary = QStringLiteral("%1\n%2 bytes · CRC32 %3 verified")
        .arg(QString::fromStdString(file.name)).arg(file.bytes.size())
        .arg(QStringLiteral("%1").arg(file.checksum, 8, 16, QLatin1Char('0')).toUpper());
    const bool showGrid = product.kind == ProductKind::Grid;
    grid_->setVisible(showGrid);
    productDetail_->setVisible(!showGrid);
    if (showGrid) {
        summary += QStringLiteral("\n%1 × %2 · Raw grid values · Geographic registration and scale unverified")
            .arg(product.columns).arg(product.rows);
        grid_->setGrid(product);
    } else if (product.kind == ProductKind::DailyIndex || product.kind == ProductKind::Notice) {
        QString text;
        for (std::size_t i = 0; i < product.values.size(); ++i)
            text += QStringLiteral("%1 %2   %3\n").arg(product.kind == ProductKind::Notice
                ? QStringLiteral("Byte") : QStringLiteral("Field")).arg(i + 1).arg(product.values[i]);
        summary += QStringLiteral("\nProduct time %1 · Raw fields").arg(timestamp(product));
        productDetail_->setPlainText(text);
    } else if (product.kind == ProductKind::Text) {
        productDetail_->setPlainText(QString::fromUtf8(reinterpret_cast<const char*>(file.bytes.data()),
            qsizetype(std::min<std::size_t>(file.bytes.size(), 8192))));
    } else {
        productDetail_->setPlainText(hexDump(file.bytes));
    }
    productSummary_->setText(summary);
}

void EwaibPage::showPacket(int row) {
    if (row < 0 || std::size_t(row) >= packets_.size()) {
        packetDetail_->clear();
        return;
    }
    const auto& packet = packets_[row];
    QString detail = QStringLiteral("%1 · File %2 · %3 bytes · PHY CRC16 passed\nCapture offset %4 s · CFO %5 Hz · SNR %6\n")
        .arg(packetType(packet.kind)).arg(packet.fileId).arg(packet.bytes.size()).arg(packet.seconds, 0, 'f', 3)
        .arg(packet.carrierOffsetHz, 0, 'f', 0).arg(db(packet.snr));
    if (packet.kind == PacketKind::Data) detail += QStringLiteral("Block %1 (zero-based)\n").arg(packet.block);
    const auto checksum = QStringLiteral("%1").arg(packet.fileChecksum, 8, 16, QLatin1Char('0')).toUpper();
    if (packet.kind == PacketKind::End)
        detail += QStringLiteral("Expected blocks %1 · File CRC32 %2\n").arg(packet.block).arg(checksum);
    if (!packet.fileName.empty())
        detail += QStringLiteral("Broadcast filename %1\n%2 file bytes · %3 blocks · File CRC32 %4\n")
            .arg(QString::fromStdString(packet.fileName)).arg(packet.fileSize).arg(packet.block).arg(checksum);
    packetDetail_->setPlainText(detail + QLatin1Char('\n') + hexDump(packet.bytes));
}
