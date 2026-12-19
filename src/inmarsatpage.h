#pragma once
#include "plutoreceiver.h"
#include <QByteArray>
#include <QProcess>
#include <QWidget>
#include <array>
#include <functional>
#include <vector>

class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QJsonObject;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class ConstellationWidget;
class SpectrumWidget;
class QTabWidget;
class QTextBrowser;

class InmarsatPage final : public QWidget {
    Q_OBJECT
public:
    explicit InmarsatPage(QWidget* parent = nullptr);
    ~InmarsatPage() override;
    void setStationAccess(std::function<QString()> root, std::function<QString()> ip,
                          std::function<bool()> available);
    bool usesPluto() const;
signals:
    void spectrumReady(const std::vector<float>& db, float sampleRate, double centerHz);

private:
    struct Channel {
        QCheckBox* enabled = nullptr;
        QDoubleSpinBox* tuning = nullptr;
        QLabel* metrics = nullptr;
        ConstellationWidget* constellation = nullptr;
        qint64 frequency = 0;
    };
    void chooseRecording();
    void applyRecordingMetadata(const QString& path);
    void start(bool live);
    void stop();
    void beginPluto();
    void setRunning(bool running);
    void parseLine(const QByteArray& line);
    void includePacket(const QJsonObject& obj);
    void showError(const QString& message);

    QProcess worker_;
    PlutoReceiver pluto_;
    std::array<Channel, 9> channels_{};
    std::function<QString()> outputRoot_;
    std::function<QString()> plutoIp_;
    std::function<bool()> plutoAvailable_;
    QLineEdit* file_ = nullptr;
    QDoubleSpinBox* center_ = nullptr;
    QDoubleSpinBox* rate_ = nullptr;
    QDoubleSpinBox* gain_ = nullptr;
    QCheckBox* fullBlocks_ = nullptr;
    SpectrumWidget* spectrum_ = nullptr;
    QPushButton* browse_ = nullptr;
    QPushButton* decode_ = nullptr;
    QPushButton* liveButton_ = nullptr;
    QPushButton* stop_ = nullptr;
    QPushButton* openOutput_ = nullptr;
    QLabel* status_ = nullptr;
    QTableWidget* packets_ = nullptr;
    QTabWidget* packetDetails_ = nullptr;
    QTextBrowser* readable_ = nullptr;
    QPlainTextEdit* hex_ = nullptr;
    QByteArray pendingLines_;
    QByteArray errors_;
    QString directory_;
    QString error_;
    bool live_ = false;
    bool stopping_ = false;
    bool finished_ = false;
};
