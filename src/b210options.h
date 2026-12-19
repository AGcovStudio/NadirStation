#pragma once

#include "uhdreceiver.h"

#include <QList>
#include <QWidget>

class QComboBox;
class QLineEdit;

class B210Options final : public QWidget {
public:
    explicit B210Options(QWidget* parent = nullptr);
    QString readAndSave(UhdReceiver::Parameters& parameters) const;

private:
    QLineEdit* serial_;
    QList<QComboBox*> choices_;
};
