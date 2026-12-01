#include "ui/SignalProcessingDialogs.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScreen>
#include <QVBoxLayout>

#include <algorithm>

SignalTransformDialog::SignalTransformDialog(const QString& signalName,
                                             const pat::DisplayTransform& initial,
                                             QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(tr("信号属性 — %1").arg(signalName));
    setMinimumWidth(430);
    auto* layout = new QVBoxLayout(this);
    auto* explanation = new QLabel(
        tr("当前信号所有显示值 = 解析值 × 显示比例/LSB 系数 + 整体纵向平移量\n"), this);
    explanation->setWordWrap(true);
    layout->addWidget(explanation);

    auto* form = new QFormLayout;
    scaleSpin_ = new QDoubleSpinBox(this);
    scaleSpin_->setObjectName(QStringLiteral("displayScaleSpin"));
    scaleSpin_->setDecimals(12);
    scaleSpin_->setRange(-1e12, 1e12);
    scaleSpin_->setValue(initial.scale);
    scaleSpin_->setSingleStep(0.1);
    offsetSpin_ = new QDoubleSpinBox(this);
    offsetSpin_->setObjectName(QStringLiteral("displayOffsetSpin"));
    offsetSpin_->setDecimals(12);
    offsetSpin_->setRange(-1e12, 1e12);
    offsetSpin_->setValue(initial.offset);
    offsetSpin_->setSingleStep(1.0);
    form->addRow(tr("显示比例 / LSB 系数"), scaleSpin_);
    form->addRow(tr("整体纵向平移量"), offsetSpin_);
    layout->addLayout(form);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel
                                          | QDialogButtonBox::Reset, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons->button(QDialogButtonBox::Reset), &QPushButton::clicked, this, [this]() {
        scaleSpin_->setValue(1.0);
        offsetSpin_->setValue(0.0);
    });
    layout->addWidget(buttons);
}

pat::DisplayTransform SignalTransformDialog::Transform() const {
    return {scaleSpin_->value(), offsetSpin_->value()};
}

DifferenceDialog::DifferenceDialog(const pat::FormatDefinition& format,
                                   int initialLeft,
                                   int initialRight,
                                   QWidget* parent,
                                   const QVector<pat::DerivedSeriesDefinition>& definitions)
    : QDialog(parent) {
    setWindowTitle(tr("信号运算"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 16, 18, 16);
    layout->setSpacing(12);
    auto* explanation = new QLabel(
        tr("两个信号须有共同时间范围。加减要求单位一致，乘除保留组合单位。"), this);
    explanation->setWordWrap(true);
    layout->addWidget(explanation);

    auto* form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setVerticalSpacing(8);
    operationCombo_ = new QComboBox(this);
    operationCombo_->setObjectName(QStringLiteral("derivedOperationCombo"));
    operationCombo_->addItem(tr("差值：A − B"),
                             static_cast<int>(pat::SeriesOperation::Difference));
    operationCombo_->addItem(tr("和值：A + B"),
                             static_cast<int>(pat::SeriesOperation::Sum));
    operationCombo_->addItem(tr("乘积：A × B"), static_cast<int>(pat::SeriesOperation::Multiply));
    operationCombo_->addItem(tr("商：A ÷ B"), static_cast<int>(pat::SeriesOperation::Divide));
    leftCombo_ = new QComboBox(this);
    leftCombo_->setObjectName(QStringLiteral("differenceLeftCombo"));
    rightCombo_ = new QComboBox(this);
    rightCombo_->setObjectName(QStringLiteral("differenceRightCombo"));
    QStringList signalLabels, fieldNames;
    QVector<int> signalIds;
    for (int i = 0; i < static_cast<int>(format.signalFormats.size()); ++i) {
        const auto& signal = format.signalFormats[static_cast<size_t>(i)];
        const QString name = signal.QualifiedDisplayName();
        const QString label = signal.unit.isEmpty() ? name
            : tr("%1 (%2)").arg(name, signal.unit);
        signalLabels.append(label);
        fieldNames.append(signal.DisplayName());
        signalIds.append(i);
    }
    for (int i = 0; i < definitions.size(); ++i) {
        fieldNames.append(definitions[i].title);
        signalLabels.append(tr("临时 #%1：%2").arg(i + 1).arg(definitions[i].title));
        signalIds.append(pat::SeriesProcessing::DerivedDisplayIndex(i));
    }
    form->addRow(tr("运算"), operationCombo_);
    alignmentCombo_ = new QComboBox(this);
    alignmentCombo_->setObjectName(QStringLiteral("differenceAlignmentCombo"));
    alignmentCombo_->addItem(tr("共同时间轴·前值保持（保留高精度时间点）"), 2);
    alignmentCombo_->addItem(tr("按 A 时间线性插值 B（适合异步连续信号）"), 1);
    alignmentCombo_->addItem(tr("严格同时间（不插值）"), 0);
    alignmentCombo_->addItem(tr("稀疏时间轴·取最近前值"), 3);
    alignmentCombo_->setToolTip(tr("稀疏时间轴使用共同时间范围内点数较少的一方；另一方取同刻值或最近前值。"));
    form->addRow(tr("时间对齐"), alignmentCombo_);
    auto addPicker = [this, form, signalLabels, signalIds, fieldNames](QComboBox* combo, int initial, const QString& side) {
        auto* box = new QWidget(this);
        auto* rows = new QVBoxLayout(box);
        rows->setContentsMargins(0, 0, 0, 0);
        auto* search = new QLineEdit(box);
        search->setObjectName(QStringLiteral("difference%1Search").arg(side));
        search->setPlaceholderText(tr("搜索信号名、分组或单位"));
        search->setClearButtonEnabled(true);
        rows->addWidget(search);
        rows->addWidget(combo);
        for (int i = 0; i < signalLabels.size(); ++i) combo->addItem(signalLabels[i], signalIds[i]);
        combo->setCurrentIndex(std::max(0, combo->findData(initial)));
        connect(search, &QLineEdit::textChanged, combo, [combo, signalLabels, signalIds, fieldNames](const QString& text) {
            const int previous = combo->currentIndex() < 0 ? -1 : combo->currentData().toInt();
            combo->clear();
            const QString query = text.trimmed();
            QVector<int> partial;
            int exactCount = 0;
            for (int i = 0; i < signalLabels.size(); ++i) {
                if (fieldNames[i].compare(query, Qt::CaseInsensitive) == 0) {
                    combo->addItem(signalLabels[i], signalIds[i]);
                    ++exactCount;
                } else if (signalLabels[i].contains(query, Qt::CaseInsensitive)) {
                    partial.append(i);
                }
            }
            for (int i : partial) combo->addItem(signalLabels[i], signalIds[i]);
            const int restored = combo->findData(previous);
            if (restored >= 0 && (exactCount == 0 || restored < exactCount)) combo->setCurrentIndex(restored);
        });
        form->addRow(tr("信号 %1").arg(side), box);
    };
    addPicker(leftCombo_, initialLeft, QStringLiteral("A"));
    addPicker(rightCombo_, initialRight, QStringLiteral("B"));
    const int fieldLimit = std::max(200, screen()->availableGeometry().width() - 150);
    for (auto* combo : {operationCombo_, alignmentCombo_, leftCombo_, rightCombo_}) {
        int textWidth = 0;
        for (int i = 0; i < combo->count(); ++i)
            textWidth = std::max(textWidth, combo->fontMetrics().horizontalAdvance(combo->itemText(i)));
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        combo->setMinimumWidth(std::min(textWidth + 48, fieldLimit));
    }
    for (auto* combo : {leftCombo_, rightCombo_}) {
        connect(combo, &QComboBox::currentTextChanged, combo, &QWidget::setToolTip);
        combo->setToolTip(combo->currentText());
    }
    const auto addTransform = [&](const QString& side, QDoubleSpinBox*& scale, QDoubleSpinBox*& offset) {
        auto* row = new QWidget(this);
        auto* fields = new QHBoxLayout(row);
        fields->setContentsMargins(0, 0, 0, 0);
        scale = new QDoubleSpinBox(row); offset = new QDoubleSpinBox(row);
        scale->setObjectName(QStringLiteral("operand%1Scale").arg(side));
        offset->setObjectName(QStringLiteral("operand%1Offset").arg(side));
        for (auto* spin : {scale, offset}) { spin->setDecimals(12); spin->setRange(-1e12, 1e12); }
        scale->setValue(1);
        fields->addWidget(new QLabel(tr("倍率"), row)); fields->addWidget(scale);
        fields->addWidget(new QLabel(tr("偏移"), row)); fields->addWidget(offset);
        form->addRow(tr("%1 换算").arg(side), row);
    };
    addTransform(QStringLiteral("A"), leftScale_, leftOffset_);
    addTransform(QStringLiteral("B"), rightScale_, rightOffset_);
    layout->addLayout(form);

    auto* swap = new QPushButton(tr("交换 A / B"), this);
    swap->setObjectName(QStringLiteral("differenceSwapButton"));
    layout->addWidget(swap, 0, Qt::AlignRight);
    connect(swap, &QPushButton::clicked, this, [this]() {
        const int left = LeftSignal(), right = RightSignal();
        findChild<QLineEdit*>(QStringLiteral("differenceASearch"))->clear();
        findChild<QLineEdit*>(QStringLiteral("differenceBSearch"))->clear();
        leftCombo_->setCurrentIndex(leftCombo_->findData(right));
        rightCombo_->setCurrentIndex(rightCombo_->findData(left));
        const auto a = LeftTransform(), b = RightTransform();
        leftScale_->setValue(b.scale); leftOffset_->setValue(b.offset);
        rightScale_->setValue(a.scale); rightOffset_->setValue(a.offset);
    });
    auto* preview = new QLabel(this);
    preview->setObjectName(QStringLiteral("differencePreview"));
    preview->setWordWrap(true);
    layout->addWidget(preview);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("创建趋势图"));
    auto validate = [this, format, definitions, preview, buttons, swap]() {
        pat::SeriesProcessing validation;
        validation.Reset(format);
        QString error;
        for (const auto& d : definitions)
            validation.AddDerived(d.leftSignal, d.rightSignal, d.operation, error, d.interpolate, d.holdPrevious,
                                  d.leftTransform, d.rightTransform, d.sparseTimeline);
        const bool selected = leftCombo_->currentIndex() >= 0 && rightCombo_->currentIndex() >= 0;
        const bool valid = selected && validation.AddDerived(LeftSignal(), RightSignal(), Operation(), error,
            Interpolate(), HoldPrevious(), LeftTransform(), RightTransform(), SparseTimeline());
        if (!selected) error = tr("没有匹配信号，请调整搜索条件并选择 A、B。");
        buttons->button(QDialogButtonBox::Ok)->setEnabled(valid);
        swap->setEnabled(selected);
        preview->setText(valid ? tr("临时 #%1 = (A × %2 + %3) %4 (B × %5 + %6)")
            .arg(definitions.size() + 1).arg(LeftTransform().scale).arg(LeftTransform().offset)
            .arg(pat::SeriesOperationSymbol(Operation()))
            .arg(RightTransform().scale).arg(RightTransform().offset) : error);
    };
    connect(leftCombo_, &QComboBox::currentIndexChanged, this, validate);
    connect(rightCombo_, &QComboBox::currentIndexChanged, this, validate);
    connect(operationCombo_, &QComboBox::currentIndexChanged, this, [this, validate] {
        if (Operation() == pat::SeriesOperation::Multiply || Operation() == pat::SeriesOperation::Divide)
            alignmentCombo_->setCurrentIndex(alignmentCombo_->findData(3));
        validate();
    });
    connect(alignmentCombo_, &QComboBox::currentIndexChanged, this, validate);
    for (auto* spin : {leftScale_, leftOffset_, rightScale_, rightOffset_})
        connect(spin, &QDoubleSpinBox::valueChanged, this, validate);
    validate();
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

int DifferenceDialog::LeftSignal() const {
    return leftCombo_->currentIndex() < 0 ? -1 : leftCombo_->currentData().toInt();
}

int DifferenceDialog::RightSignal() const {
    return rightCombo_->currentIndex() < 0 ? -1 : rightCombo_->currentData().toInt();
}

pat::SeriesOperation DifferenceDialog::Operation() const {
    return static_cast<pat::SeriesOperation>(operationCombo_->currentData().toInt());
}

bool DifferenceDialog::Interpolate() const {
    return alignmentCombo_->currentData().toInt() == 1;
}

bool DifferenceDialog::HoldPrevious() const {
    return alignmentCombo_->currentData().toInt() == 2;
}

bool DifferenceDialog::SparseTimeline() const {
    return alignmentCombo_->currentData().toInt() == 3;
}

pat::DisplayTransform DifferenceDialog::LeftTransform() const { return {leftScale_->value(), leftOffset_->value()}; }
pat::DisplayTransform DifferenceDialog::RightTransform() const { return {rightScale_->value(), rightOffset_->value()}; }
