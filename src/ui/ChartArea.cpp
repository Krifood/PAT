#include "ui/ChartArea.h"

#include "ui/SignalTreeWidget.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDataStream>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QHash>
#include <QLabel>
#include <QPushButton>
#include <QHBoxLayout>
#include <QPalette>
#include <QTimer>
#include <QStringList>
#include <QMimeData>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSizePolicy>
#include <QSplitter>
#include <QVBoxLayout>

#include <QtGlobal>
#include <QtCharts/QChart>

#include <algorithm>
#include <cmath>
#include <limits>

ChartArea::ChartArea(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    scrollArea_->viewport()->setAutoFillBackground(true);
    container_ = new QWidget(scrollArea_);
    container_->setAutoFillBackground(true);
    auto* containerLayout = new QVBoxLayout(container_);
    containerLayout->setContentsMargins(0, 0, 0, 0);
    emptyState_ = new QWidget(container_);
    emptyState_->setObjectName("chartEmptyState");
    auto* emptyLayout = new QVBoxLayout(emptyState_);
    emptyLayout->addStretch();
    auto* title = new QLabel(tr("开始分析数据"), emptyState_);
    title->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(title);
    emptyHint_ = new QLabel(emptyState_);
    emptyHint_->setObjectName("chartEmptyHint");
    emptyHint_->setWordWrap(true);
    emptyHint_->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(emptyHint_);
    auto* actions = new QHBoxLayout;
    actions->addStretch();
    const auto addAction = [&](const QString& text, const QString& name, auto signal) {
        auto* button = new QPushButton(text, emptyState_);
        button->setObjectName(name);
        connect(button, &QPushButton::clicked, this, signal);
        actions->addWidget(button);
    };
    addAction(tr("打开格式…"), "emptyOpenFormat", &ChartArea::OpenFormatRequested);
    addAction(tr("打开数据…"), "emptyOpenData", &ChartArea::OpenDataRequested);
    addAction(tr("导入混合日志…"), "emptyImportMixed", &ChartArea::ImportMixedRequested);
    actions->addStretch();
    emptyLayout->addLayout(actions);
    emptyLayout->addStretch();
    containerLayout->addWidget(emptyState_, 1);
    splitter_ = new QSplitter(Qt::Vertical, container_);
    splitter_->setChildrenCollapsible(false);
    splitter_->setHandleWidth(0);
    containerLayout->addWidget(splitter_);
    container_->setLayout(containerLayout);
    scrollArea_->setWidget(container_);
    layout->addWidget(scrollArea_, /*stretch=*/1);

    scrollArea_->viewport()->setAcceptDrops(true);
    scrollArea_->viewport()->installEventFilter(this);
    container_->setAcceptDrops(true);
    container_->installEventFilter(this);

    connect(splitter_, &QSplitter::splitterMoved, this, [this](int, int index) {
        const QList<int> sizes = splitter_ ? splitter_->sizes() : QList<int>{};
        if (sizes.isEmpty()) return;
        const int widgetIndex = std::clamp(index, 0, static_cast<int>(sizes.size() - 1));
        chartHeight_ = sizes.value(widgetIndex);
        UpdateChartHeights();
    });
    ApplyThemeSurface();
}

void ChartArea::SetSeries(const QVector<pat::Series>* series) {
    series_ = series;
}

void ChartArea::SetTheme(const AppTheme& theme) {
    theme_ = theme;
    ApplyThemeSurface();
    RefreshCharts();
}

void ChartArea::ApplyThemeSurface() {
    if (!scrollArea_ || !container_ || !splitter_) return;
    QPalette canvasPalette = scrollArea_->palette();
    canvasPalette.setColor(QPalette::Window, theme_.canvasBackground);
    scrollArea_->viewport()->setPalette(canvasPalette);
    container_->setPalette(canvasPalette);
    splitter_->setStyleSheet(QStringLiteral("QSplitter::handle:vertical { background: transparent; }"));
}

void ChartArea::SetDerivedSeries(const QVector<pat::Series>* series) {
    derivedSeries_ = series;
}

void ChartArea::SetDisplayTransforms(const QHash<int, pat::DisplayTransform>& transforms) {
    transforms_ = transforms;
}

void ChartArea::SetDisplayGroups(const QVector<DisplayGroup>& groups) {
    groups_ = groups;
    const auto rank = [&](const auto& group) {
        const auto index = preferredOrder_.indexOf(group.signalIndices);
        return index < 0 ? preferredOrder_.size() : index;
    };
    std::stable_sort(groups_.begin(), groups_.end(), [&](const auto& left, const auto& right) {
        return rank(left) < rank(right);
    });
}

void ChartArea::SetStatistics(const pat::SeriesStatistics& stats) {
    stats_ = stats;
    hasStats_ = true;
    minXSpan_ = stats_.minStep;
    if (!hasCurrentRange_) {
        currentMinX_ = 0.0;
        currentMaxX_ = std::max(1.0, stats_.maxX);
        hasCurrentRange_ = true;
    }
}

void ChartArea::SetTimeUnit(const QString& unit) {
    const QString normalized = unit.trimmed().isEmpty() ? QStringLiteral("s") : unit.trimmed();
    axisTitle_ = tr("时间 (%1)").arg(normalized);
}

void ChartArea::SetAxisTitle(const QString& title) {
    axisTitle_ = title;
}

void ChartArea::ResetSessionView() {
    sharedVerticalGuides_.clear();
    preferredOrder_.clear();
    hasStats_ = false;
    hasCurrentRange_ = false;
    currentMinX_ = 0.0;
    currentMaxX_ = 0.0;
    ClearCharts();
}

void ChartArea::RefreshLiveData(bool followLatest) {
    if (!series_ || !hasStats_) return;
    if (charts_.isEmpty()) {
        BuildCharts();
        if (!followLatest) return;
    }
    const double maxX = followLatest ? std::max(1.0, stats_.maxX) : currentMaxX_;
    const double minX = followLatest ? std::max(0.0, maxX - 2000.0) : currentMinX_;
    if (followLatest) {
        ApplyXRange(minX, maxX);
    } else if (hasCurrentRange_) {
        UpdateVisibleYRanges(currentMinX_, currentMaxX_);
        RefreshVisibleSeries(currentMinX_, currentMaxX_);
    }
}

void ChartArea::SetMaxVisiblePoints(int maxPoints) {
    if (maxPoints <= 0) return;
    maxVisiblePoints_ = maxPoints;
    if (hasCurrentRange_) {
        RefreshVisibleSeries(currentMinX_, currentMaxX_);
    }
}

void ChartArea::ResetXRange() {
    if (!hasStats_) return;
    ApplyXRange(0.0, std::max(1.0, stats_.maxX));
    emit VisibleRangeChanged(currentMinX_, currentMaxX_);
}

void ChartArea::SetVisibleRange(double minX, double maxX) {
    HandleXRangeRequested(minX, maxX);
}

void ChartArea::RefreshData() {
    for (int i = 0; i < charts_.size(); ++i) {
        QVector<const pat::Series*> sources;
        QVector<pat::DisplayTransform> transforms;
        for (int index : charts_[i]->SeriesIndices()) {
            sources.append(ResolveSeries(index));
            transforms.append(ResolveTransform(index));
        }
        charts_[i]->SetDisplaySources(sources, transforms);
    }
    if (hasCurrentRange_) ApplyXRange(currentMinX_, currentMaxX_);
}

void ChartArea::RefreshCharts() {
    BuildCharts();
}

bool ChartArea::eventFilter(QObject* obj, QEvent* event) {
    if (obj == scrollArea_->viewport() && event->type() == QEvent::Resize) {
        QTimer::singleShot(0, this, [this]() { UpdateChartHeights(); });
    }
    if (obj == scrollArea_->viewport() || obj == container_) {
        auto* widget = qobject_cast<QWidget*>(obj);
        if (!widget) return QWidget::eventFilter(obj, event);

        auto chartAt = [widget](const QPoint& localPos) -> SignalChartView* {
            const QPoint globalPos = widget->mapToGlobal(localPos);
            QWidget* hovered = QApplication::widgetAt(globalPos);
            while (hovered) {
                if (auto* chart = qobject_cast<SignalChartView*>(hovered)) return chart;
                hovered = hovered->parentWidget();
            }
            return nullptr;
        };

        if (event->type() == QEvent::DragEnter) {
            auto* dragEvent = static_cast<QDragEnterEvent*>(event);
            const auto* mime = dragEvent->mimeData();
            if (!mime) return false;
            const bool isSignalDrag = mime->hasFormat(SignalTreeWidget::SIGNAL_INDICES_MIME);
            const bool isChartDrag = mime->hasFormat(SignalChartView::CHART_REORDER_MIME);
            if (!isSignalDrag && !isChartDrag) return false;

            const QPoint pos = dragEvent->position().toPoint();
            if (auto* target = chartAt(pos)) {
                const QPoint chartPos = target->mapFromGlobal(widget->mapToGlobal(pos));
                QDragEnterEvent forwarded(chartPos,
                                          dragEvent->possibleActions(),
                                          mime,
                                          dragEvent->buttons(),
                                          dragEvent->modifiers());
                forwarded.setDropAction(dragEvent->dropAction());
                QCoreApplication::sendEvent(target, &forwarded);
                if (forwarded.isAccepted()) {
                    dragEvent->acceptProposedAction();
                } else {
                    dragEvent->ignore();
                }
                return true;
            }

            if (isSignalDrag) {
                dragEvent->acceptProposedAction();
                return true;
            }
        } else if (event->type() == QEvent::DragMove) {
            auto* dragEvent = static_cast<QDragMoveEvent*>(event);
            const auto* mime = dragEvent->mimeData();
            if (!mime) return false;
            const bool isSignalDrag = mime->hasFormat(SignalTreeWidget::SIGNAL_INDICES_MIME);
            const bool isChartDrag = mime->hasFormat(SignalChartView::CHART_REORDER_MIME);
            if (!isSignalDrag && !isChartDrag) return false;

            const QPoint pos = dragEvent->position().toPoint();
            if (auto* target = chartAt(pos)) {
                const QPoint chartPos = target->mapFromGlobal(widget->mapToGlobal(pos));
                QDragMoveEvent forwarded(chartPos,
                                         dragEvent->possibleActions(),
                                         mime,
                                         dragEvent->buttons(),
                                         dragEvent->modifiers());
                forwarded.setDropAction(dragEvent->dropAction());
                QCoreApplication::sendEvent(target, &forwarded);
                if (forwarded.isAccepted()) {
                    dragEvent->acceptProposedAction();
                } else {
                    dragEvent->ignore();
                }
                return true;
            }

            if (isSignalDrag) {
                dragEvent->acceptProposedAction();
                return true;
            }
        } else if (event->type() == QEvent::Drop) {
            auto* dropEvent = static_cast<QDropEvent*>(event);
            const auto* mime = dropEvent->mimeData();
            if (!mime) return false;
            const bool isSignalDrag = mime->hasFormat(SignalTreeWidget::SIGNAL_INDICES_MIME);
            const bool isChartDrag = mime->hasFormat(SignalChartView::CHART_REORDER_MIME);
            if (!isSignalDrag && !isChartDrag) return false;

            const QPoint pos = dropEvent->position().toPoint();
            if (auto* target = chartAt(pos)) {
                const QPoint chartPos = target->mapFromGlobal(widget->mapToGlobal(pos));
                QDropEvent forwarded(QPointF(chartPos),
                                     dropEvent->possibleActions(),
                                     mime,
                                     dropEvent->buttons(),
                                     dropEvent->modifiers());
                forwarded.setDropAction(dropEvent->dropAction());
                QCoreApplication::sendEvent(target, &forwarded);
                if (forwarded.isAccepted()) {
                    dropEvent->acceptProposedAction();
                } else {
                    dropEvent->ignore();
                }
                return true;
            }

            if (isSignalDrag) {
                QByteArray payload = mime->data(SignalTreeWidget::SIGNAL_INDICES_MIME);
                QDataStream stream(&payload, QIODevice::ReadOnly);
                QVector<int> indices;
                stream >> indices;
                if (!indices.isEmpty()) {
                    emit SignalsDropped(indices);
                    dropEvent->acceptProposedAction();
                    return true;
                }
            }
        }
    }

    return QWidget::eventFilter(obj, event);
}

void ChartArea::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    UpdateChartHeights();
}

void ChartArea::HandleCursorMoved(double cursorX) {
    emit TimeCursorMoved(cursorX);
    sharedCursorX_ = cursorX;
    cursorActive_ = true;
    for (auto* chart : charts_) {
        if (chart) chart->SetCursorX(cursorX);
    }
}

void ChartArea::HandleCursorLeft() {
    emit TimeCursorLeft();
    cursorActive_ = false;
    for (auto* chart : charts_) {
        if (chart) chart->HideCursor();
    }
}

void ChartArea::HandleXRangeRequested(double minX, double maxX) {
    ApplyXRange(minX, maxX);
    emit VisibleRangeChanged(currentMinX_, currentMaxX_);
}

void ChartArea::HandleResetXRange() {
    ResetXRange();
}

void ChartArea::HandleMergeDropped(const QVector<int>& indices, int targetIndex) {
    Q_UNUSED(targetIndex)
    emit MergeRequested(indices);
}

void ChartArea::HandleChartMergeRequested(int fromIndex, int toIndex) {
    if (fromIndex < 0 || toIndex < 0 || fromIndex >= groups_.size() || toIndex >= groups_.size()) return;
    if (fromIndex == toIndex) return;
    const auto& fromGroup = groups_[fromIndex];
    const auto& toGroup = groups_[toIndex];
    if (std::any_of(fromGroup.signalIndices.begin(), fromGroup.signalIndices.end(),
                    [](int index) { return index < 0; })
        || std::any_of(toGroup.signalIndices.begin(), toGroup.signalIndices.end(),
                       [](int index) { return index < 0; })) return;

    QVector<int> merged = toGroup.signalIndices;
    const auto& source = fromGroup.signalIndices;
    for (int idx : source) {
        if (idx >= 0 && !merged.contains(idx)) merged.append(idx);
    }
    if (merged.size() < 2) return;
    emit MergeRequested(merged);
}

void ChartArea::HandleReorderRequested(int fromIndex, int toIndex) {
    if (fromIndex < 0 || toIndex < 0 || fromIndex >= groups_.size() || toIndex >= groups_.size()) return;
    if (fromIndex == toIndex) return;

    if (!splitter_ || charts_.size() != groups_.size()) return;
    auto* focused = charts_.value(focusedChart_, nullptr);
    groups_.move(fromIndex, toIndex);
    charts_.move(fromIndex, toIndex);
    splitter_->insertWidget(toIndex, charts_[toIndex]);
    focusedChart_ = focused ? charts_.indexOf(focused) : -1;
    preferredOrder_.clear();
    for (int i = 0; i < charts_.size(); ++i) {
        preferredOrder_.append(groups_[i].signalIndices);
        charts_[i]->SetViewIndex(i);
        charts_[i]->SetXAxisVisible(focusedChart_ < 0 ? i == charts_.size() - 1 : i == focusedChart_);
    }
    emit ReorderRequested(fromIndex, toIndex);
}

void ChartArea::HandleHideSignalsRequested(const QVector<int>& indices) {
    emit HideSignalsRequested(indices);
}

void ChartArea::BuildCharts() {
    const auto guideKey = [](const QVector<int>& indices) {
        QStringList parts;
        for (int idx : indices) parts.append(QString::number(idx));
        return parts.join(',');
    };
    QHash<QString, QVector<GuideLine>> savedGuides;
    QHash<QString, bool> savedDenseGrid;
    QHash<QString, bool> savedGuideReadoutsHidden;
    for (const auto* chart : charts_) {
        if (chart) {
            savedGuides.insert(guideKey(chart->SeriesIndices()), chart->GuideLines());
            savedDenseGrid.insert(guideKey(chart->SeriesIndices()), chart->DenseGrid());
            savedGuideReadoutsHidden.insert(guideKey(chart->SeriesIndices()), chart->GuideReadoutsHidden());
        }
    }
    ClearCharts();

    if (!series_ || groups_.isEmpty() || !splitter_) return;
    if (!hasStats_) return;

    const double viewMinX = hasCurrentRange_ ? currentMinX_ : 0.0;
    const double viewMaxX = hasCurrentRange_ ? currentMaxX_ : std::max(1.0, stats_.maxX);
    const auto& palette = theme_.seriesColors;

    for (int groupIndex = 0; groupIndex < groups_.size(); ++groupIndex) {
        const auto& group = groups_[groupIndex];
        double groupMinY = -1.0;
        double groupMaxY = 1.0;

        QVector<QVector<QPointF>> seriesSamples(group.signalIndices.size());

        auto* view = new SignalChartView(splitter_);
        view->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        view->SetTheme(theme_);
        connect(view, &SignalChartView::ClearAllDisplaysRequested, this, &ChartArea::ClearAllDisplaysRequested);
        connect(view, &SignalChartView::ExportSamplesRequested, this, &ChartArea::ExportSamplesRequested);
        view->Configure(group.title,
                        group.unit,
                        axisTitle_,
                        group.merged,
                        palette,
                        group.signalIndices,
                        seriesSamples,
                        series_,
                        groupMinY,
                        groupMaxY,
                        viewMinX,
                        viewMaxX,
                        groupIndex);
        QVector<const pat::Series*> displaySources;
        QVector<pat::DisplayTransform> displayTransforms;
        displaySources.reserve(group.signalIndices.size());
        displayTransforms.reserve(group.signalIndices.size());
        for (int displayIndex : group.signalIndices) {
            displaySources.append(ResolveSeries(displayIndex));
            displayTransforms.append(ResolveTransform(displayIndex));
        }
        view->SetDisplaySources(displaySources, displayTransforms);
        view->SetXAxisVisible(groupIndex == groups_.size() - 1);
        view->SetPlotLeftMargin(std::max(44.0, view->YLabelWidth() + 14.0));
        view->SetGuideLines(savedGuides.value(guideKey(group.signalIndices)));
        view->SetDenseGrid(savedDenseGrid.value(guideKey(group.signalIndices)));
        view->SetGuideReadoutsHidden(savedGuideReadoutsHidden.value(guideKey(group.signalIndices)));

        connect(view, &SignalChartView::CursorMoved, this, &ChartArea::HandleCursorMoved);
        connect(view, &SignalChartView::AxisLayoutChanged, this, &ChartArea::AlignYAxisMargins);
        connect(view, &SignalChartView::FocusRequested, this, [this, view] {
            const auto groupIndex = charts_.indexOf(view);
            if (groupIndex < 0) return;
            focusedChart_ = focusedChart_ == groupIndex ? -1 : groupIndex;
            for (int i = 0; i < charts_.size(); ++i) {
                charts_[i]->setVisible(focusedChart_ < 0 || i == focusedChart_);
                charts_[i]->SetXAxisVisible(focusedChart_ < 0 ? i == charts_.size() - 1 : i == focusedChart_);
            }
            UpdateChartHeights();
        });
        connect(view, &SignalChartView::GuidesEdited, this, [this, view] {
            sharedVerticalGuides_.clear();
            for (const auto& guide : view->GuideLines())
                if (guide.orientation == GuideOrientation::Vertical) sharedVerticalGuides_.append(guide);
            for (auto* other : charts_) {
                if (other == view) continue;
                QVector<GuideLine> updated;
                for (const auto& guide : other->GuideLines())
                    if (guide.orientation == GuideOrientation::Horizontal) updated.append(guide);
                updated += sharedVerticalGuides_;
                other->SetGuideLines(updated);
            }
        });
        auto restored = view->GuideLines();
        if (!sharedVerticalGuides_.isEmpty()) {
            restored.erase(std::remove_if(restored.begin(), restored.end(), [](const GuideLine& guide) {
                return guide.orientation == GuideOrientation::Vertical;
            }), restored.end());
            restored += sharedVerticalGuides_;
            view->SetGuideLines(restored);
        }
        connect(view, &SignalChartView::CursorLeft, this, &ChartArea::HandleCursorLeft);
        connect(view, &SignalChartView::XRangeRequested, this, &ChartArea::HandleXRangeRequested);
        connect(view, &SignalChartView::ResetXRangeRequested, this, &ChartArea::HandleResetXRange);
        connect(view, &SignalChartView::MergeDropped, this, &ChartArea::HandleMergeDropped);
        connect(view, &SignalChartView::ChartMergeRequested, this, &ChartArea::HandleChartMergeRequested);
        connect(view, &SignalChartView::ReorderRequested, this, &ChartArea::HandleReorderRequested);
        connect(view, &SignalChartView::HideSignalsRequested, this, &ChartArea::HandleHideSignalsRequested);
        connect(view, &SignalChartView::SplitRequested, this, &ChartArea::SplitRequested);
        connect(view, &SignalChartView::TransformRequested, this, &ChartArea::TransformRequested);

        splitter_->addWidget(view);
        splitter_->setStretchFactor(splitter_->indexOf(view), 1);
        charts_.append(view);
    }

    emptyState_->setVisible(charts_.isEmpty());
    UpdateChartHeights();
    ApplyXRange(viewMinX, viewMaxX);
}

void ChartArea::ClearCharts() {
    if (emptyState_) emptyState_->show();
    if (emptyHint_) emptyHint_->setText(series_ && !series_->isEmpty()
        ? tr("暂无显示曲线。请在左侧勾选信号，或搜索后勾选结果。\n拖动子图标题可合并，双击子图可放大，右键查看分析工具。")
        : tr("普通数据：先打开格式，再打开数据，最后勾选信号。\nVMC 混合日志：直接选择“导入混合日志”，无需先加载格式。"));
    focusedChart_ = -1;
    charts_.clear();
    cursorActive_ = false;
    if (!splitter_) return;
    while (splitter_->count() > 0) {
        auto* widget = splitter_->widget(0);
        if (!widget) break;
        widget->setParent(nullptr);
        widget->deleteLater();
    }
}

void ChartArea::ApplyXRange(double minX, double maxX) {
    if (!hasStats_) return;
    const double boundMin = 0.0;
    const double boundMax = std::max(1.0, stats_.maxX);
    minX = std::max(boundMin, minX);
    maxX = std::min(boundMax, maxX);
    if (maxX <= minX) return;

    if (maxX - minX < minXSpan_) {
        const double center = (minX + maxX) * 0.5;
        minX = center - minXSpan_ * 0.5;
        maxX = center + minXSpan_ * 0.5;
        if (minX < boundMin) {
            minX = boundMin;
            maxX = std::min(boundMax, boundMin + minXSpan_);
        }
        if (maxX > boundMax) {
            maxX = boundMax;
            minX = std::max(boundMin, boundMax - minXSpan_);
        }
        if (maxX <= minX) return;
    }

    currentMinX_ = minX;
    currentMaxX_ = maxX;
    hasCurrentRange_ = true;

    for (auto* chart : charts_) {
        if (chart) chart->SetXAxisRange(minX, maxX);
    }

    UpdateVisibleYRanges(minX, maxX);
    RefreshVisibleSeries(minX, maxX);
    UpdateRangeContext();

    if (cursorActive_) {
        if (sharedCursorX_ < currentMinX_) sharedCursorX_ = currentMinX_;
        if (sharedCursorX_ > currentMaxX_) sharedCursorX_ = currentMaxX_;
        for (auto* chart : charts_) {
            if (chart) chart->SetCursorX(sharedCursorX_);
        }
    }
}

void ChartArea::UpdateVisibleYRanges(double minX, double maxX) {
    for (auto* chart : charts_) {
        double minY = -1.0;
        double maxY = 1.0;
        if (chart && ComputeGroupRange(chart->SeriesIndices(), minY, maxY, minX, maxX)) {
            chart->SetYAxisRange(minY, maxY);
        }
    }
    AlignYAxisMargins();
}

void ChartArea::RefreshVisibleSeries(double minX, double maxX) {
    if (!series_) return;

    for (int i = 0; i < charts_.size(); ++i) {
        auto* chart = charts_[i];
        if (!chart) continue;
        QVector<QVector<QPointF>> samples;
        QStringList extrema;
        const auto& indices = chart->SeriesIndices();
        samples.reserve(indices.size());
        for (int idx : indices) {
            const auto* source = ResolveSeries(idx);
            if (!source) {
                samples.append(QVector<QPointF>{});
                extrema.append(QString{});
                continue;
            }
            double low = std::numeric_limits<double>::infinity();
            double high = -std::numeric_limits<double>::infinity();
            const auto transform = ResolveTransform(idx);
            const auto first = std::lower_bound(source->samples.cbegin(), source->samples.cend(), minX,
                [](const QPointF& p, double x) { return p.x() < x; });
            for (auto it = first; it != source->samples.cend() && it->x() <= maxX; ++it) {
                const double value = transform.Apply(it->y());
                if (!std::isfinite(value)) continue;
                low = std::min(low, value); high = std::max(high, value);
            }
            extrema.append(std::isfinite(low)
                ? tr("max: %1 %3\nmin: %2 %3").arg(QString::number(high, 'g', 10),
                    QString::number(low, 'g', 10), source->unit)
                : tr("max: —\nmin: —（当前区间无有效数据）"));
            const int widthLimit = std::max(200, static_cast<int>(chart->chart()->plotArea().width() * 1.5));
            samples.append(ApplyTransform(
                DecimateSamples(source->samples, minX, maxX,
                                std::min(maxVisiblePoints_, widthLimit)),
                ResolveTransform(idx)));
        }
        chart->SetSeriesSamples(samples);
        chart->SetExtremaText(extrema);
    }
}

QVector<QPointF> ChartArea::DecimateSamples(const QVector<QPointF>& samples,
                                            double minX,
                                            double maxX,
                                            int maxPoints) const {
    if (samples.isEmpty()) return {};
    if (maxPoints <= 0) return {};
    if (maxX < minX) std::swap(minX, maxX);

    auto begin = samples.begin();
    auto end = samples.end();
    auto startIt = std::lower_bound(begin, end, minX, [](const QPointF& p, double x) { return p.x() < x; });
    auto endIt = std::upper_bound(startIt, end, maxX, [](double x, const QPointF& p) { return x < p.x(); });
    const int count = static_cast<int>(endIt - startIt);
    if (count <= 0) return {};
    if (count <= maxPoints) {
        return QVector<QPointF>(startIt, endIt);
    }

    const int bucketCount = std::max(1, maxPoints / 2);
    const double span = maxX - minX;
    const double bucketSize = span > 0.0 ? span / bucketCount : 1.0;

    QVector<QPointF> out;
    out.reserve(maxPoints);
    out.append(*startIt);
    for (int b = 0; b < bucketCount; ++b) {
        const double bx0 = minX + bucketSize * b;
        const double bx1 = (b == bucketCount - 1) ? maxX : (bx0 + bucketSize);
        auto b0 = std::lower_bound(startIt, endIt, bx0, [](const QPointF& p, double x) { return p.x() < x; });
        auto b1 = std::lower_bound(b0, endIt, bx1, [](const QPointF& p, double x) { return p.x() < x; });
        if (b0 == b1) continue;
        if (std::any_of(b0, b1, [](const QPointF& p) { return !std::isfinite(p.y()); })) {
            // Keep a gap in the overview rather than joining across invalid samples.
            out.append({b0->x(), qQNaN()});
            continue;
        }
        auto minIt = b0;
        auto maxIt = b0;
        for (auto it = b0; it != b1; ++it) {
            if (it->y() < minIt->y()) minIt = it;
            if (it->y() > maxIt->y()) maxIt = it;
        }
        if (minIt <= maxIt) {
            out.append(*minIt);
            if (maxIt != minIt) out.append(*maxIt);
        } else {
            out.append(*maxIt);
            if (maxIt != minIt) out.append(*minIt);
        }
        if (out.size() >= maxPoints) break;
    }
    out.append(*(endIt - 1));
    return out;
}

bool ChartArea::ComputeGroupRange(const QVector<int>& indices, double& outMinY, double& outMaxY,
                                  double minX, double maxX) const {
    if (!series_) return false;
    bool hasRange = false;
    outMinY = -1.0;
    outMaxY = 1.0;

    for (int idx : indices) {
        const auto* source = ResolveSeries(idx);
        if (!source) continue;
        const auto& series = *source;
        const auto transform = ResolveTransform(idx);
        const auto begin = std::lower_bound(series.samples.begin(), series.samples.end(), minX,
                                            [](const QPointF& point, double x) { return point.x() < x; });
        const auto end = std::upper_bound(begin, series.samples.end(), maxX,
                                          [](double x, const QPointF& point) { return x < point.x(); });
        for (auto it = begin; it != end; ++it) {
            const double value = transform.Apply(it->y());
            if (!std::isfinite(value)) continue;
            if (!hasRange) {
                outMinY = outMaxY = value;
                hasRange = true;
            } else {
                outMinY = std::min(outMinY, value);
                outMaxY = std::max(outMaxY, value);
            }
        }
    }

    if (!hasRange) return false;
    if (outMinY == outMaxY) {
        const double delta = std::abs(outMinY) > 1.0 ? std::abs(outMinY) * 0.1 : 1.0;
        outMinY -= delta;
        outMaxY += delta;
    } else {
        const double padding = (outMaxY * .5 - outMinY * .5) * .16;
        if (std::isfinite(outMinY - padding)) outMinY -= padding;
        if (std::isfinite(outMaxY + padding)) outMaxY += padding;
    }
    return true;
}

const pat::Series* ChartArea::ResolveSeries(int displayIndex) const {
    if (displayIndex >= 0) {
        if (!series_ || displayIndex >= series_->size()) return nullptr;
        return &series_->at(displayIndex);
    }
    const int derivedIndex = pat::SeriesProcessing::DerivedStorageIndex(displayIndex);
    if (!derivedSeries_ || derivedIndex < 0 || derivedIndex >= derivedSeries_->size()) return nullptr;
    return &derivedSeries_->at(derivedIndex);
}

pat::DisplayTransform ChartArea::ResolveTransform(int displayIndex) const {
    return transforms_.value(displayIndex, pat::DisplayTransform{});
}

QVector<QPointF> ChartArea::ApplyTransform(const QVector<QPointF>& samples,
                                           const pat::DisplayTransform& transform) const {
    if (transform.IsIdentity()) return samples;
    QVector<QPointF> transformed;
    transformed.reserve(samples.size());
    for (const auto& point : samples) {
        transformed.append(QPointF(point.x(), transform.Apply(point.y())));
    }
    return transformed;
}

void ChartArea::UpdateChartHeights() {
    if (!splitter_ || !scrollArea_) return;
    const int viewportHeight = scrollArea_->viewport()->height();
    minChartHeight_ = std::max(150, viewportHeight / 5);
    maxChartHeight_ = std::max(minChartHeight_, viewportHeight);
    chartHeight_ = std::clamp(chartHeight_, minChartHeight_, maxChartHeight_);

    for (auto* chart : charts_) {
        if (!chart) continue;
        chart->setMinimumHeight(focusedChart_ < 0 ? minChartHeight_ : maxChartHeight_);
        chart->setMaximumHeight(maxChartHeight_);
    }

    QList<int> sizes;
    for (int i = 0; i < splitter_->count(); ++i) sizes.append(chartHeight_);
    if (!sizes.isEmpty()) {
        splitter_->setSizes(sizes);
    }
}

void ChartArea::UpdateRangeContext() {
    ChartRangeContext context;
    context.globalMinX = 0.0;
    context.globalMaxX = std::max(1.0, stats_.maxX);
    context.currentMinX = currentMinX_;
    context.currentMaxX = currentMaxX_;
    context.minSpan = minXSpan_;
    context.hasCurrentRange = hasCurrentRange_;

    for (auto* chart : charts_) {
        if (chart) chart->SetRangeContext(context);
    }
}

void ChartArea::AlignYAxisMargins() {
    qreal commonMargin = 44.0;
    for (const auto* chart : charts_) {
        if (chart) commonMargin = std::max(commonMargin, chart->YLabelWidth() + 14.0);
    }
    for (auto* chart : charts_) {
        if (chart) chart->SetPlotLeftMargin(commonMargin);
    }
}
