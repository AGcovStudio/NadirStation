#pragma once

#include "dcpqt.h"
#include <QWidget>
#include <deque>
#include <functional>

class QLabel;
class QComboBox;
class QPlainTextEdit;
class QTableWidget;
class ConstellationWidget;
class SnrTrend;
class DcpSeries;

class DcpPage : public QWidget {
public:
    explicit DcpPage(QWidget* parent = nullptr);
    void setCenter(double hz);
    void setActive(bool active);
    void resetSession();
    void applyUpdate(const DcpUpdatePtr& update);
    void setPresetAction(const std::function<void()>& action);

private:
    void present();
    void showReport(int row);
    void showSeries();
    void showCarrier();

    QLabel* summary_ = nullptr;
    QLabel* reportTitle_ = nullptr;
    QLabel* carrierTitle_ = nullptr;
    QComboBox* seriesChoice_ = nullptr;
    QTableWidget* reportsView_ = nullptr;
    QTableWidget* carriersView_ = nullptr;
    QPlainTextEdit* text_ = nullptr;
    QPlainTextEdit* raw_ = nullptr;
    class QPushButton* preset_ = nullptr;
    ConstellationWidget* constellation_ = nullptr;
    SnrTrend* cnTrend_ = nullptr;
    DcpSeries* series_ = nullptr;
    std::vector<nadirstation::dcp::Report> reports_;
    std::vector<nadirstation::dcp::Carrier> carriers_;
    struct CarrierHistory {
        nadirstation::dcp::Carrier carrier;
        double lastSeen = 0.0;
        double lastPoint = -1.0;
        std::deque<float> cn;
    };
    std::vector<CarrierHistory> histories_;
    double centerHz_ = 1697000000.0;
    double seconds_ = 0.0;
    double chosenCarrier_ = 0.0;
    bool autoFollow_ = true;
    bool active_ = false;
};
