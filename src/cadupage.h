#pragma once

#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QTableWidget;
class QThread;

class CaduPage final : public QWidget {
public:
    explicit CaduPage(const QString& outputRoot, QWidget* parent = nullptr);
    ~CaduPage() override;

private:
    void updateProfile();
    void setBusy(bool busy);
    void start();

    QComboBox* profile_;
    QComboBox* exportMode_;
    QLineEdit* input_;
    QLineEdit* output_;
    QLineEdit* key_;
    QWidget* keyRow_;
    QLabel* keyLabel_;
    QLineEdit* tle_;
    QWidget* tleRow_;
    QLabel* tleLabel_;
    QLabel* status_;
    QProgressBar* progress_;
    QTableWidget* channels_;
    QPushButton* start_;
    QPushButton* stop_;
    QPushButton* open_;
    QThread* job_ = nullptr;
    QString resultFolder_;
};
