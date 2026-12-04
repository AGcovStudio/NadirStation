// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The settings the selected receiver declares, drawn where the hand-written device panels used to
// be. The rows are the same ones the panel has always had -- device index, bias tee, the gain
// stages, the server address -- but they come from IReceiverPlugin::fields() instead of from a
// branch per device in the window. That is what makes a new SDR a new DLL: its list entry and its
// rows arrive with it.
//
// The display name and the Pluto's address live elsewhere on purpose; this widget covers only what
// belongs in the receive panel.

#include <nadir/sdk/IReceiver.h>

#include <QHash>
#include <QList>
#include <QObject>
#include <QVariant>

class QGridLayout;

// Not a widget: the rows go straight into the panel's form, so they line up with the Input list and
// the rest of the left column exactly as the hand-written rows did. A nested widget would have its
// own label column and sit a few pixels off.
class ReceiverOptions : public QObject {
    Q_OBJECT
public:
    explicit ReceiverOptions(QGridLayout* form, QObject* parent = nullptr);

    // Rebuilds the rows for this receiver. An unknown id, or one with nothing to declare, leaves
    // the widget empty and hidden.
    void setReceiver(const QString& id);
    QString receiverId() const { return receiverId_; }

    bool hasField(const QString& key) const;
    QVariant value(const QString& key) const;
    QString textValue(const QString& key) const;
    void setValue(const QString& key, const QVariant& value);

    // Copies every declared field into `request.extras`, under the keys the plugin asked for.
    void applyTo(nadir::sdk::ReceiverRequest& request) const;

    // While receiving: the rows are the link's setup, so they are fixed.
    void setRunning(bool running);

signals:
    void changed();

private:
    QWidget* makeField(const nadir::sdk::DeviceField& field);
    void rebuild();
    QVariant stored(const nadir::sdk::DeviceField& field) const;
    void store(const QString& key, const QVariant& value);

    QString receiverId_;
    QGridLayout* fieldLayout_ = nullptr;
    int firstRow_ = 0;       // where our rows start in the panel's grid
    QList<QWidget*> rowWidgets_;   // every label and field we added, to take them out again
    QList<nadir::sdk::DeviceField> fields_;
    QHash<QString, QWidget*> widgets_;
    bool running_ = false;
};
