#pragma once
#include <QtWidgets>
#include <QTimeZone>
#include <functional>

struct PlanRule {
    int satellite, source, start, duration, period;
    bool enabled;
    QDate date;
    // Periods are wall-clock minutes. All repeating periods divide a day.
    bool matches(const QDateTime& time) const {
        if (!enabled) return false;
        const int minute = time.time().hour() * 60 + time.time().minute();
        if (period) return (minute - start + 1440) % period < duration;
        const auto delta = date.daysTo(time.date()) * 1440 + minute - start;
        return delta >= 0 && delta < duration;
    }
    bool overlaps(const PlanRule& other) const {
        if (!enabled || !other.enabled) return false;
        if (!period && !other.period) {
            const auto delta = date.daysTo(other.date) * 1440 + other.start - start;
            return delta < duration && delta > -other.duration;
        }
        const int cycle = period && other.period ? std::min(period, other.period) : std::max(period, other.period);
        const int delta = (other.start - start + 1440) % cycle;
        return delta < duration || cycle - delta < other.duration;
    }
};

class PlanPage final : public QWidget {
    QList<PlanRule> rules;
    QComboBox *zone = new QComboBox, *clock = new QComboBox, *sat = new QComboBox,
              *source = new QComboBox, *repeat = new QComboBox;
    QTimeEdit *from = new QTimeEdit, *until = new QTimeEdit;
    QDateEdit* date = new QDateEdit;
    QCheckBox* enabled = new QCheckBox("Enabled");
    QPushButton *run = new QPushButton("Start plan"), *preset = new QPushButton("ELEKTRO-L preset"),
                *add = new QPushButton("+ Add rule"), *remove = new QPushButton("Delete"),
                *save = new QPushButton("Save rule");
    QLabel *summary = new QLabel, *next = new QLabel, *message = new QLabel;
    QTableWidget* table = new QTableWidget(0,5);
    QPlainTextEdit* log = new QPlainTextEdit;
    QWidget *editor = new QWidget, *timeline = new QWidget;
    QTimer timer;
    int editing = -1, current = -1;
    bool running = false, draining = false;
    QString lastView;
    QTimeZone displayZone() const {
        return zone->currentIndex() == 0 ? QTimeZone::systemTimeZone() : QTimeZone(zone->currentData().toByteArray());
    }
    QTimeZone ruleZone() const {
        return clock->currentIndex() == 0 ? QTimeZone::systemTimeZone() : QTimeZone(clock->currentData().toByteArray());
    }
    static QString hm(int minutes) { return QTime(0,0).addSecs(minutes*60).toString("HH:mm"); }
    QString name(int id) const { return sat->itemText(sat->findData(id)); }
    int indexAt(const QDateTime& utc) const { return indexAt(utc, ruleZone()); }
    int indexAt(const QDateTime& utc, const QTimeZone& tz) const {
        const auto t = utc.toTimeZone(tz);
        for (int i=0; i<rules.size(); ++i) if (rules[i].matches(t)) return i;
        return -1;
    }
    void note(const QString& text) {
        log->appendPlainText(QDateTime::currentDateTimeUtc().toString("HH:mm:ss 'UTC'    ") + text);
    }
    void persist() {
        QVariantList list;
        for (const auto& r : rules)
            list.append(QVariantMap{{"sat",r.satellite},{"source",r.source},{"start",r.start},{"duration",r.duration},
                                    {"period",r.period},{"enabled",r.enabled},{"date",r.date}});
        QSettings settings("AGcov","NadirStation");
        settings.setValue("plan/v1",QVariantMap{{"rules",list},{"zone",zone->currentData()},{"clock",clock->currentData()}});
    }
    bool valid(const PlanRule& r, int skip) const {
        if (sat->findData(r.satellite)<0 || source->findData(r.source)<0 || repeat->findData(r.period)<0 ||
            r.start<0 || r.start>=1440 || r.duration<=0 || r.duration>(r.period ? r.period : 1440) ||
            (!r.period && !r.date.isValid())) return false;
        for (int i=0; i<rules.size(); ++i) if (i!=skip && rules[i].overlaps(r)) return false;
        return true;
    }
    void edit(int i) {
        editing=i;
        const auto r=i<0 ? PlanRule{15,source->currentData().toInt(),0,30,1440,true,
                                    QDateTime::currentDateTimeUtc().toTimeZone(ruleZone()).date()} : rules[i];
        sat->setCurrentIndex(sat->findData(r.satellite));
        source->setCurrentIndex(source->findData(r.source));
        repeat->setCurrentIndex(repeat->findData(r.period));
        date->setDate(r.date.isValid()?r.date:QDate::currentDate());
        date->setEnabled(!r.period);
        from->setTime(QTime(0,0).addSecs(r.start*60));
        until->setTime(QTime(0,0).addSecs((r.start+r.duration)*60));
        enabled->setChecked(r.enabled);
        remove->setEnabled(i>=0);
        message->clear();
    }
    void rebuild(int selected) {
        QSignalBlocker block(table);
        table->setRowCount(int(rules.size()));
        for (int i=0; i<rules.size(); ++i) {
            const auto& r=rules[i];
            const QStringList cells{r.enabled?"On":"Off",name(r.satellite),
                hm(r.start)+" – "+hm(r.start+r.duration)+(r.start+r.duration>=1440?" +1d":""),
                r.period ? repeat->itemText(repeat->findData(r.period)) : r.date.toString("yyyy-MM-dd"),
                source->itemText(source->findData(r.source))};
            for (int c=0; c<cells.size(); ++c) table->setItem(i,c,new QTableWidgetItem(cells[c]));
        }
        if (selected>=0) table->selectRow(selected);
        edit(selected);
        lastView.clear();
        persist();
        refresh(QDateTime::currentDateTimeUtc());
    }
    void refresh(const QDateTime& now) {
        const auto tz=displayZone();
        const auto local=now.toTimeZone(tz);
        summary->setText(local.toString("ddd dd MMM   HH:mm:ss  t") + "    /    " + now.toUTC().toString("HH:mm:ss 'UTC'"));
        const auto key=local.toString("yyyyMMddHHmm ttt")+QString::number(current)+QString::number(running);
        if (key==lastView) return;
        lastView=key;
        for(int i=0;i<rules.size();++i) {
            auto* item=table->item(i,0);
            item->setText(i==current?"Active":rules[i].enabled?"On":"Off");
            item->setForeground(i==current?QColor("#83d5a3"):QColor("#bcc6ce"));
        }
        const auto origin=now.addSecs(-now.time().second());
        const auto scheduleZone=ruleZone();
        int index=indexAt(origin,scheduleZone);
        next->setText("No change in the next 24 hours");
        for(int m=1;m<=1440;++m) {
            const auto instant=origin.addSecs(m*60);
            const int other=indexAt(instant,scheduleZone);
            if(other==index) continue;
            next->setText(QString("Next   %1    %2   ·   in %3 min")
                .arg(instant.toTimeZone(tz).toString("ddd HH:mm"),other<0?"Idle":name(rules[other].satellite)).arg(m));
            break;
        }
        timeline->update();
    }
    bool eventFilter(QObject* target,QEvent* event) override {
        if(target!=timeline || event->type()!=QEvent::Paint) return QWidget::eventFilter(target,event);
        QPainter painter(timeline);
        const auto tz=displayZone();
        auto now=QDateTime::currentDateTimeUtc();
        const int offset=now.toTimeZone(tz).time().minute()%30;
        auto start=now.addSecs(-offset*60-now.time().second());
        const int w=timeline->width();
        int left=0;
        const auto scheduleZone=ruleZone();
        int idx=indexAt(start,scheduleZone);
        for(int m=1;m<=360;++m) {
            const int other=indexAt(start.addSecs(m*60),scheduleZone);
            if(other==idx && m<360) continue;
            const int right=w*m/360;
            const QString text=idx<0?"Idle":name(rules[idx].satellite);
            const bool lrit=text.contains("LRIT");
            const QRect box(left,24,right-left-1,40);
            painter.fillRect(box,idx<0?QColor("#292d32"):lrit?QColor("#214038"):QColor("#203c54"));
            painter.setPen(idx<0?QColor("#9ca9b4"):lrit?QColor("#abe4cc"):QColor("#bee1ff"));
            painter.drawText(box.adjusted(7,0,-4,0),Qt::AlignVCenter,painter.fontMetrics().elidedText(
                text.startsWith("ELEKTRO-L ")?text.mid(10):text,Qt::ElideRight,std::max(0,box.width()-11)));
            left=right;
            idx=other;
        }
        painter.setPen(QColor("#adb8c4"));
        for(int m=0;m<360;m+=30) painter.drawText(w*m/360,16,start.addSecs(m*60).toTimeZone(tz).toString("HH:mm"));
        painter.setPen(Qt::white);
        painter.drawLine(w*offset/360,21,w*offset/360,67);
        return true;
    }
public:
    std::function<bool()> available;
    std::function<bool()> hardwareReady;
    std::function<bool(int,int)> start;
    std::function<bool(int,int)> owns;
    std::function<void()> stop;
    void drained() { draining=false; }
    void pause(const QString& reason) {
        running=false;
        if(current>=0 && owns(rules[current].satellite,rules[current].source)) {
            draining=true;
            stop();
        }
        current=-1;
        run->setText("Start plan");
        editor->setEnabled(true);
        preset->setEnabled(true);
        add->setEnabled(true);
        clock->setEnabled(true);
        note(reason);
        message->setText(reason);
        lastView.clear();
    }
    void tick(const QDateTime& utc) {
        if (running && !draining) {
            const int desired=indexAt(utc);
            if (current>=0 && !owns(rules[current].satellite,rules[current].source)) {
                pause("Plan paused. The receiver stopped or changed.");
            } else if (desired!=current) {
                if(current>=0) {
                    note("Finalizing "+name(rules[current].satellite));
                    current=-1;
                    draining=true;
                    stop();
                } else if(!hardwareReady()) {
                    message->setText("Waiting for the previous receiver to close...");
                } else if(!available()) {
                    pause("Plan paused. Receiver busy.");
                } else if(start(rules[desired].satellite,rules[desired].source)) {
                    message->clear();
                    current=desired;
                    note("Started "+name(rules[current].satellite));
                } else pause("Start failed. Check Live settings.");
            }
        }
        if (isVisible()) refresh(utc);
    }
    PlanPage(QComboBox* satellites,QComboBox* inputs);
};
