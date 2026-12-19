#include "dcppage.h"
#include "constellationwidget.h"
#include "snrtrend.h"
#include "uikit.h"

#include <QComboBox>
#include <QFontDatabase>
#include <QHeaderView>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <tuple>

using nadirstation::dcp::Carrier;
using nadirstation::dcp::Report;

namespace {
QTableWidget* table(const QStringList& headers) {
    auto* view = new QTableWidget(0, int(headers.size()));
    view->setHorizontalHeaderLabels(headers);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setAlternatingRowColors(true);
    view->verticalHeader()->hide();
    view->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    view->horizontalHeader()->setStretchLastSection(true);
    return view;
}

void row(QTableWidget* view, int index, const QStringList& cells) {
    for (int col = 0; col < cells.size(); ++col) {
        auto* item = view->item(index, col);
        if (!item) {
            item = new QTableWidgetItem;
            view->setItem(index, col, item);
        }
        if (item->text() != cells[col]) item->setText(cells[col]);
    }
}

QString dbLabel(float value) {
    return std::isfinite(value) ? QString::number(value, 'f', 1) + QStringLiteral(" dB")
                                : QStringLiteral("—");
}

QString address(const Report& report) {
    return QStringLiteral("%1").arg(report.address, 6, 16, QLatin1Char('0')).toUpper();
}

QString station(const QString& text) {
    static const QRegularExpression field(QStringLiteral(R"((?:^|\s)NAME\s+([A-Za-z0-9_-]+)|(?:^|\s)ID:([A-Za-z0-9_-]+)|:NAME\s+([A-Za-z0-9_-]+))"));
    const auto match = field.match(text);
    for (int i = 1; i <= 3; ++i)
        if (!match.captured(i).isEmpty()) return match.captured(i);
    return {};
}

struct Field {
    QString name;
    QString text;
    std::vector<double> numbers;
};

std::vector<Field> fields(const QString& message) {
    static const QRegularExpression labels(QStringLiteral(R"(:([A-Z][A-Z0-9]{1,7})\b)"));
    static const QRegularExpression counted(QStringLiteral(R"(^\d+\s+#\d+\s*)"));
    static const QRegularExpression channel(QStringLiteral(R"(^/\d+\s*)"));
    static const QRegularExpression word(QStringLiteral(R"(\s+)"));
    static const QRegularExpression number(QStringLiteral(R"(^([+-]?\d+(?:\.\d+)?)(V)?$)"));
    auto names = labels.globalMatch(message);
    if (!names.hasNext()) return {};
    auto current = names.next();
    std::vector<Field> result;
    while (current.hasMatch()) {
        const auto next = names.hasNext() ? names.next() : QRegularExpressionMatch{};
        const auto start = current.capturedEnd();
        const auto stop = next.hasMatch() ? next.capturedStart() : message.size();
        Field field{current.captured(1), message.mid(start, stop - start).trimmed(), {}};
        // IA5 deployments use station-specific conventions. These are display tokens.
        if (field.name == QStringLiteral("PRS") || field.name == QStringLiteral("PR2") ||
            field.name == QStringLiteral("RAD") || field.name == QStringLiteral("BAT")) {
            QString values = field.text;
            values.remove(counted);
            values.remove(channel);
            for (const auto& token : values.split(word, Qt::SkipEmptyParts)) {
                auto numeric = number.match(token);
                if (numeric.hasMatch())
                    field.numbers.push_back(numeric.captured(1).toDouble());
                else if (token.contains(QLatin1Char('?')) || token.startsWith(QLatin1Char('/')))
                    field.numbers.push_back(std::numeric_limits<double>::quiet_NaN());
            }
        }
        result.push_back(std::move(field));
        current = next;
    }
    return result;
}
} // namespace

class DcpSeries : public QWidget {
public:
    DcpSeries() { setMinimumHeight(120); }

    void setData(std::vector<double> values) { data_ = std::move(values); update(); }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor(20, 21, 23));
        const QRectF plot = QRectF(rect()).adjusted(59, 13, -14, -25);
        double lo = std::numeric_limits<double>::infinity(), hi = -lo;
        for (double value : data_) {
            if (!std::isfinite(value)) continue;
            lo = std::min(lo, value);
            hi = std::max(hi, value);
        }
        if (!std::isfinite(lo)) {
            p.setPen(QColor(170, 173, 179));
            p.drawText(rect(), Qt::AlignCenter, QStringLiteral("No valid numeric samples"));
            return;
        }
        const double guard = std::max(0.5, (hi - lo) * .07);
        lo -= guard;
        hi += guard;
        for (int i = 0; i < 3; ++i) {
            const qreal y = plot.top() + plot.height() * i / 2.0;
            p.setPen(QColor(47, 49, 54));
            p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
            p.setPen(QColor(158, 163, 170));
            p.drawText(QRectF(2, y - 9, 50, 18), Qt::AlignRight | Qt::AlignVCenter,
                       QString::number(hi - (hi - lo) * i / 2.0, 'g', 6));
        }
        p.drawText(QRectF(plot.left(), plot.bottom() + 4, plot.width(), 18), Qt::AlignCenter,
                   QStringLiteral("Sample index"));
        p.drawText(QRectF(plot.left(), plot.bottom() + 4, 30, 18), Qt::AlignLeft, QStringLiteral("1"));
        p.drawText(QRectF(plot.right() - 36, plot.bottom() + 4, 36, 18), Qt::AlignRight,
                   QString::number(data_.size()));
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(QColor(84, 191, 184), 1.5));
        p.setBrush(QColor(84, 191, 184));
        std::optional<QPointF> previous;
        for (std::size_t i = 0; i < data_.size(); ++i) {
            if (!std::isfinite(data_[i])) { previous.reset(); continue; }
            const qreal x = data_.size() > 1 ? plot.left() + plot.width() * double(i) / double(data_.size() - 1) : plot.center().x();
            const QPointF point(x, plot.bottom() - (data_[i] - lo) / (hi - lo) * plot.height());
            if (previous) p.drawLine(*previous, point);
            p.drawEllipse(point, 2.4, 2.4);
            previous = point;
        }
    }

private:
    std::vector<double> data_;
};

DcpPage::DcpPage(QWidget* parent) : QWidget(parent) {
    using namespace nadirstation::ui;
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    preset_ = new QPushButton(QStringLiteral("Use DCP preset"));
    auto head = card(QStringLiteral("DCP Reports"), preset_,
                     QStringLiteral("International DCP · 100 bit/s Manchester PM · BCH station address and odd parity"));
    summary_ = label(QStringLiteral("Select the DCP preset, then start receiving and decoding, or open an I/Q recording."), "CardHint");
    head.body->addWidget(summary_);
    layout->addWidget(head.frame);

    auto* columns = new QSplitter(Qt::Horizontal);
    auto* left = new QWidget;
    auto* rail = new QVBoxLayout(left);
    rail->setContentsMargins(0, 0, 0, 0);
    auto reportCard = card(QStringLiteral("Reports"), nullptr, QStringLiteral("Select a burst to see the recovered fields and bytes"));
    reportsView_ = table({QStringLiteral("Sync"), QStringLiteral("Address"), QStringLiteral("MHz"), QStringLiteral("Parity"),
                          QStringLiteral("Status"), QStringLiteral("Station")});
    reportCard.body->addWidget(reportsView_);
    rail->addWidget(reportCard.frame, 3);
    auto carrierCard = card(QStringLiteral("Carrier candidates"), nullptr, QStringLiteral("Narrowband peaks tracked in the current input"));
    carriersView_ = table({QStringLiteral("MHz"), QStringLiteral("C/N · 600 Hz"), QStringLiteral("Eb/N₀"), QStringLiteral("Status")});
    carrierCard.body->addWidget(carriersView_);
    rail->addWidget(carrierCard.frame, 2);
    columns->addWidget(left);

    auto* right = new QWidget;
    auto* panels = new QVBoxLayout(right);
    panels->setContentsMargins(0, 0, 0, 0);
    auto* visual = new QSplitter(Qt::Horizontal);
    auto instruments = card(QStringLiteral("Decoded values"), nullptr, QStringLiteral("Raw transmitted values · gaps indicate missing or invalid tokens"));
    seriesChoice_ = new QComboBox;
    instruments.body->addWidget(seriesChoice_);
    series_ = new DcpSeries;
    instruments.body->addWidget(series_, 1);
    visual->addWidget(instruments.frame);
    auto radio = card(QStringLiteral("Signal"), nullptr, QString());
    carrierTitle_ = label(QStringLiteral("Waiting for reception"), "CardHint");
    radio.body->addWidget(carrierTitle_);
    constellation_ = new ConstellationWidget;
    constellation_->setTint(QColor(84, 191, 184));
    constellation_->setAnnotation(QStringLiteral("Manchester PM constellation"), QStringLiteral("Half-bit averages · normalized I/Q"));
    radio.body->addWidget(constellation_, 3);
    cnTrend_ = new SnrTrend;
    radio.body->addWidget(cnTrend_, 1);
    visual->addWidget(radio.frame);
    visual->setStretchFactor(0, 3);
    visual->setStretchFactor(1, 2);
    panels->addWidget(visual, 3);

    auto detail = card(QStringLiteral("Report contents"), nullptr, QString());
    reportTitle_ = label(QStringLiteral("Waiting for a BCH-verified address"), "CardHint");
    detail.body->addWidget(reportTitle_);
    auto* tabs = new QTabWidget;
    text_ = new QPlainTextEdit;
    raw_ = new QPlainTextEdit;
    for (auto* view : {text_, raw_}) {
        view->setReadOnly(true);
        view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    }
    tabs->addTab(text_, QStringLiteral("IA5 text"));
    tabs->addTab(raw_, QStringLiteral("Raw bytes"));
    detail.body->addWidget(tabs);
    panels->addWidget(detail.frame, 2);
    columns->addWidget(right);
    columns->setStretchFactor(0, 5);
    columns->setStretchFactor(1, 7);
    layout->addWidget(columns, 1);

    connect(reportsView_, &QTableWidget::currentCellChanged, this, [this](int r, int, int, int) { showReport(r); showCarrier(); });
    connect(reportsView_, &QTableWidget::cellClicked, this, [this](int, int) { autoFollow_ = false; });
    connect(carriersView_, &QTableWidget::cellClicked, this, [this](int r, int) {
        if (r >= 0 && r < int(carriers_.size())) {
            chosenCarrier_ = carriers_[r].offsetHz;
            cnTrend_->clear();
            showCarrier();
        }
    });
    connect(seriesChoice_, &QComboBox::currentIndexChanged, this, [this] { showSeries(); });
}

void DcpPage::setPresetAction(const std::function<void()>& action) {
    connect(preset_, &QPushButton::clicked, this, [action] { action(); });
}

void DcpPage::setCenter(double hz) { centerHz_ = hz; if (active_) present(); }

void DcpPage::setActive(bool active) { active_ = active; if (active_) present(); }

void DcpPage::resetSession() {
    seconds_ = 0;
    chosenCarrier_ = 0;
    autoFollow_ = true;
    reports_.clear();
    carriers_.clear();
    histories_.clear();
    cnTrend_->clear();
    constellation_->setPoints({});
    carrierTitle_->setText(QStringLiteral("Waiting for reception"));
    if (active_) present();
}

void DcpPage::applyUpdate(const DcpUpdatePtr& update) {
    seconds_ = update->seconds;
    if (update->carriersUpdated) {
        carriers_ = update->carriers;
        for (const auto& carrier : carriers_) {
            auto match = std::find_if(histories_.begin(), histories_.end(), [&carrier](const CarrierHistory& h) {
                return std::abs(h.carrier.offsetHz - carrier.offsetHz) < 270;
            });
            if (match == histories_.end()) {
                if (histories_.size() == 128) {
                    const auto oldest = std::min_element(histories_.begin(), histories_.end(), [](const auto& a, const auto& b) {
                        return a.lastSeen < b.lastSeen;
                    });
                    histories_.erase(oldest);
                }
                histories_.push_back({carrier, seconds_, -1.0, {}});
                match = std::prev(histories_.end());
            }
            match->lastSeen = seconds_;
            auto points = std::move(match->carrier.points);
            const float eb = match->carrier.ebn0;
            match->carrier = carrier;
            if (carrier.points.empty()) match->carrier.points = std::move(points);
            if (!std::isfinite(carrier.ebn0)) match->carrier.ebn0 = eb;
            if (seconds_ - match->lastPoint >= .5) {
                if (match->lastPoint >= 0 && seconds_ - match->lastPoint > 1.0)
                    match->cn.push_back(std::numeric_limits<float>::quiet_NaN());
                match->cn.push_back(carrier.cn);
                while (match->cn.size() > 120) match->cn.pop_front();
                match->lastPoint = seconds_;
            }
        }
    }
    for (const auto& report : update->reports) {
        const auto found = std::find_if(reports_.begin(), reports_.end(), [&report](const Report& item) {
            return item.addressWord == report.addressWord && std::abs(item.syncSeconds - report.syncSeconds) < .15;
        });
        if (found == reports_.end()) {
            if (reports_.size() == 250) reports_.erase(reports_.begin());
            reports_.push_back(report);
        } else {
            *found = report;
        }
    }
    if (active_) present();
}

void DcpPage::present() {
    int reportRow = reportsView_->currentRow();
    {
        QSignalBlocker block(reportsView_);
        reportsView_->setRowCount(int(reports_.size()));
        for (int i = 0; i < int(reports_.size()); ++i) {
            const auto& r = reports_[i];
            row(reportsView_, i, {QString::number(r.syncSeconds, 'f', 2) + QStringLiteral(" s"), address(r),
                QString::number((centerHz_ + r.offsetHz) / 1e6, 'f', 6),
                QStringLiteral("%1 / %2").arg(r.validBytes()).arg(r.payload.size()),
                r.final ? (r.endMarker ? (r.validBytes() == int(r.payload.size()) ? QStringLiteral("Complete") :
                    QStringLiteral("End · parity errors")) : QStringLiteral("Partial")) : QStringLiteral("Receiving"),
                station(QString::fromStdString(r.text()))});
        }
        if (!reports_.empty() && (autoFollow_ || reportRow < 0)) {
            reportRow = int(reports_.size()) - 1;
            for (int i = reportRow; i >= 0; --i) {
                const auto decoded = fields(QString::fromStdString(reports_[i].text()));
                if (std::any_of(decoded.begin(), decoded.end(), [](const Field& f) {
                        return std::any_of(f.numbers.begin(), f.numbers.end(), [](double v) { return std::isfinite(v); });
                    })) {
                    reportRow = i;
                    break;
                }
            }
            reportsView_->selectRow(reportRow);
        }
    }
    int complete = 0;
    for (const auto& r : reports_) complete += r.final && r.endMarker && r.validBytes() == int(r.payload.size());
    if (seconds_ > 0)
        summary_->setText(QStringLiteral("%1 tracked carriers  ·  %2 address-verified reports  ·  %3 complete")
                          .arg(carriers_.size()).arg(reports_.size()).arg(complete));

    carriersView_->setRowCount(int(carriers_.size()));
    for (int i = 0; i < int(carriers_.size()); ++i) {
        const auto& c = carriers_[i];
        row(carriersView_, i, {QString::number((centerHz_ + c.offsetHz) / 1e6, 'f', 6), dbLabel(c.cn), dbLabel(c.ebn0),
                              c.synchronized ? QStringLiteral("Receiving") : QStringLiteral("Tracking")});
    }
    showReport(reportRow);
    showCarrier();
}

void DcpPage::showCarrier() {
    if (histories_.empty()) return;
    const int index = reportsView_->currentRow();
    const double reportOffset = index >= 0 && index < int(reports_.size()) ? reports_[index].offsetHz : 0.0;
    const double desired = chosenCarrier_ != 0 ? chosenCarrier_ : reportOffset;
    const auto best = std::max_element(histories_.begin(), histories_.end(), [desired](const CarrierHistory& a, const CarrierHistory& b) {
        const auto rank = [desired](const CarrierHistory& h) {
            const bool matches = desired != 0 && std::abs(h.carrier.offsetHz - desired) < 390;
            return std::tuple{matches, !h.carrier.points.empty(), h.lastSeen};
        };
        return rank(a) < rank(b);
    });
    const auto& c = best->carrier;
    const bool historical = seconds_ - best->lastSeen > .8;
    carrierTitle_->setText(QStringLiteral("%1 MHz  ·  C/N %2  ·  Eb/N₀ %3%4")
        .arg((centerHz_ + c.offsetHz) / 1e6, 0, 'f', 6)
        .arg(dbLabel(c.cn), dbLabel(c.ebn0), historical ? QStringLiteral("  ·  Last seen") : QString()));
    constellation_->setPoints(c.points);
    cnTrend_->clear();
    for (float cn : best->cn) cnTrend_->push(cn);
}

void DcpPage::showReport(int index) {
    if (index < 0 || index >= int(reports_.size())) {
        reportTitle_->setText(QStringLiteral("Waiting for a BCH-verified address"));
        text_->clear();
        raw_->clear();
        QSignalBlocker block(seriesChoice_);
        seriesChoice_->clear();
        series_->setData({});
        return;
    }
    const auto& r = reports_[index];
    const auto clean = QString::fromStdString(r.text());
    reportTitle_->setText(QStringLiteral("Address %1  ·  BCH %2  ·  %3 parity-valid bytes  ·  %4")
        .arg(address(r), QString::number(r.addressWord, 16).rightJustified(8, QLatin1Char('0')).toUpper())
        .arg(r.validBytes()).arg(r.endMarker ? QStringLiteral("End marker verified") :
                                 r.final ? QStringLiteral("End marker unavailable") : QStringLiteral("Receiving")));
    if (text_->toPlainText() != clean) text_->setPlainText(clean);
    const QByteArray byteView(reinterpret_cast<const char*>(r.payload.data()), qsizetype(r.payload.size()));
    const auto hex = QString::fromLatin1(byteView.toHex(' ')).toUpper();
    if (raw_->toPlainText() != hex) raw_->setPlainText(hex);
    const auto preserve = seriesChoice_->currentText();
    {
        QSignalBlocker block(seriesChoice_);
        seriesChoice_->clear();
        for (const auto& f : fields(clean)) {
            if (f.numbers.empty()) continue;
            seriesChoice_->addItem(f.name);
            QVariantList values;
            for (const auto& n : f.numbers) values.append(n);
            seriesChoice_->setItemData(seriesChoice_->count() - 1, values);
            seriesChoice_->setItemData(seriesChoice_->count() - 1, f.text, Qt::ToolTipRole);
        }
        const auto same = seriesChoice_->findText(preserve);
        if (same >= 0) seriesChoice_->setCurrentIndex(same);
    }
    showSeries();
}

void DcpPage::showSeries() {
    const auto variants = seriesChoice_->currentData().toList();
    std::vector<double> values;
    for (const auto& v : variants) values.push_back(v.toDouble());
    series_->setData(std::move(values));
}
