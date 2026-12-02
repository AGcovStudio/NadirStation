#pragma once
// FY-4C HRIT packets page: what the DVB-S2 receiver (fy4hrit.h) gets out of the transport stream.
// Link and rescue counters, the PSI as decoded (PAT / PMT / SDT), every PID with its packet count and
// TS scrambling bits, the MPE sections' scrambling bits, the IP flows with their byte entropy, an
// overall verdict on encryption, and the latest non-null TS packets with a hex view.
// Fed by NadirStationDecoder::fy4Snapshot (twice a second while FY-4C HRIT is decoding).
#include "fy4hrit.h"
#include <QWidget>

class QLabel;
class QTableWidget;
class QPlainTextEdit;
class QPushButton;

class Fy4HritPage : public QWidget {
    Q_OBJECT
public:
    explicit Fy4HritPage(QWidget* parent = nullptr);
    void setActive(bool active) { active_ = active; if (active_ && have_) present(); }

public slots:
    void setSnapshot(const nadirstation::fy4hrit::Snapshot& s);

private:
    void present();
    void showPacket(int row);
    nadirstation::fy4hrit::Snapshot last_;
    bool have_ = false, active_ = false, paused_ = false;
    QLabel *lock_ = nullptr, *modcod_ = nullptr, *snr_ = nullptr, *carrier_ = nullptr, *frames_ = nullptr,
           *rescue_ = nullptr, *ts_ = nullptr, *mpe_ = nullptr, *verdict_ = nullptr, *folder_ = nullptr;
    QTableWidget *pids_ = nullptr, *flows_ = nullptr, *packets_ = nullptr;
    QPlainTextEdit *psi_ = nullptr, *hex_ = nullptr;
    QPushButton* pause_ = nullptr;
};
