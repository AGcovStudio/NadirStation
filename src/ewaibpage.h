#pragma once

#include "ewaibqt.h"

#include <QWidget>
#include <functional>
#include <deque>

class ConstellationWidget;
class EwaibGrid;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class SnrTrend;

class EwaibPage final : public QWidget {
public:
    explicit EwaibPage(QWidget* parent = nullptr);
    void setPresetAction(std::function<void()> action) { selectPreset_ = std::move(action); }
    void resetSession();
    void applyUpdate(const EwaibUpdatePtr& update);

private:
    void showProduct(int row);
    void showPacket(int row);

    QLabel* status_ = nullptr;
    QLabel* packetStats_ = nullptr;
    QLabel* fileStats_ = nullptr;
    QLabel* productSummary_ = nullptr;
    QPlainTextEdit* productDetail_ = nullptr;
    QPlainTextEdit* packetDetail_ = nullptr;
    EwaibGrid* grid_ = nullptr;
    QTableWidget* productList_ = nullptr;
    QTableWidget* packetList_ = nullptr;
    ConstellationWidget* scope_ = nullptr;
    SnrTrend* trend_ = nullptr;
    QPushButton* openArchive_ = nullptr;
    QString archive_;
    std::function<void()> selectPreset_;
    double lastTrend_ = -1.0;
    bool lastCarrier_ = false;
    std::vector<nadirstation::ewaib::File> files_;
    std::deque<nadirstation::ewaib::Packet> packets_;
};
