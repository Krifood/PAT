#pragma once

#include "core/FormatDefinition.h"
#include "core/SeriesProcessing.h"

#include <QDialog>

class QComboBox;
class QDoubleSpinBox;

class SignalTransformDialog : public QDialog {
    Q_OBJECT

public:
    SignalTransformDialog(const QString& signalName,
                          const pat::DisplayTransform& initial,
                          QWidget* parent = nullptr);

    pat::DisplayTransform Transform() const;

private:
    QDoubleSpinBox* scaleSpin_ = nullptr;
    QDoubleSpinBox* offsetSpin_ = nullptr;
};

class DifferenceDialog : public QDialog {
    Q_OBJECT

public:
    DifferenceDialog(const pat::FormatDefinition& format,
                     int initialLeft,
                     int initialRight,
                     QWidget* parent = nullptr,
                     const QVector<pat::DerivedSeriesDefinition>& definitions = {});

    int LeftSignal() const;
    int RightSignal() const;
    pat::SeriesOperation Operation() const;
    bool Interpolate() const;
    bool HoldPrevious() const;
    bool SparseTimeline() const;
    pat::DisplayTransform LeftTransform() const;
    pat::DisplayTransform RightTransform() const;

private:
    QComboBox* operationCombo_ = nullptr;
    QComboBox* alignmentCombo_ = nullptr;
    QComboBox* leftCombo_ = nullptr;
    QComboBox* rightCombo_ = nullptr;
    QDoubleSpinBox *leftScale_ = nullptr, *leftOffset_ = nullptr;
    QDoubleSpinBox *rightScale_ = nullptr, *rightOffset_ = nullptr;
};
