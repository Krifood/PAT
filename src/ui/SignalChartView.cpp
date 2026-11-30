#include "ui/SignalChartView.h"

#include "ui/SignalTreeWidget.h"
#include "ui/CompactValueAxis.h"
#include "ui/PlotGridStyle.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDataStream>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QGraphicsEllipseItem>
#include <QGraphicsLineItem>
#include <QGraphicsRectItem>
#include <QGraphicsSimpleTextItem>
#include <QFont>
#include <QFontMetricsF>
#include <QHideEvent>
#include <QLabel>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QMenu>
#include <QEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QObject>
#include <QPainter>
#include <QPen>
#include <QRubberBand>
#include <QResizeEvent>
#include <QWheelEvent>
#include <QSizeF>
#include <QScreen>
#include <QStringList>

#include <QtCharts/QChart>
#include <QtCharts/QLegend>
#include <QtCharts/QLineSeries>
#include <QtCharts/QValueAxis>

#include <algorithm>
#include <QSignalBlocker>
#include <QGraphicsLayout>
#include <QTimer>
#include <QToolButton>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace {

// Query measurements, never synthesize a value between samples. Gaps and
// uncovered time ranges have no reading; duplicate timestamps use the last update.
const QPointF* NearestSample(const QVector<QPointF>& samples, double x) {
    if (samples.isEmpty() || !std::isfinite(x)
        || x < samples.first().x() || x > samples.last().x()) return nullptr;
    auto after = std::upper_bound(samples.cbegin(), samples.cend(), x,
        [](double key, const QPointF& point) { return key < point.x(); });
    auto selected = after == samples.cbegin() ? after : after - 1;
    if (selected->x() != x && after != samples.cend()) {
        if (!std::isfinite(selected->y()) || !std::isfinite(after->y())) return nullptr;
        // Explicit previous-value-hold derived curves carry a pre-update point
        // at the next timestamp. Do not read the new value before that update.
        if (after + 1 != samples.cend() && after->x() == (after + 1)->x()
            && after->y() == selected->y()) return &*selected;
        if (after->x() - x < x - selected->x()) {
            selected = std::upper_bound(after, samples.cend(), after->x(),
                [](double key, const QPointF& point) { return key < point.x(); }) - 1;
        }
    }
    return std::isfinite(selected->y()) ? &*selected : nullptr;
}

// A finite path is continuous inside this X interval. Its clipped extremes
// describe every Y position occupied by the line in the strip.
std::optional<std::pair<double, double>> PathYRange(
    const QList<QPointF>& points, double left, double right, qsizetype& budget) {
    if (points.isEmpty() || points.first().x() > right || points.last().x() < left)
        return std::nullopt;

    auto first = std::lower_bound(points.cbegin(), points.cend(), left,
        [](const QPointF& point, double x) { return point.x() < x; });
    const auto end = std::upper_bound(first, points.cend(), right,
        [](double x, const QPointF& point) { return x < point.x(); });
    const qsizetype count = end - first;
    if (count > budget) {
        budget = -1;
        return std::nullopt;
    }
    budget -= count;

    double low = std::numeric_limits<double>::infinity();
    double high = -low;
    const auto include = [&](double y) {
        low = std::min(low, y);
        high = std::max(high, y);
    };
    const auto includeBoundary = [&](auto next, double x) {
        if (next == points.cbegin() || next == points.cend()) return;
        const auto& a = *(next - 1);
        const auto& b = *next;
        if (a.x() < x && x < b.x())
            include(std::lerp(a.y(), b.y(), (x - a.x()) / (b.x() - a.x())));
    };
    includeBoundary(first, left);
    includeBoundary(end, right);
    for (; first != end; ++first) include(first->y());
    return std::pair{low, high};
}

// Paint a backing plate, not a glyph outline: outlines obscure small text.
class CursorValueLabel final : public QGraphicsSimpleTextItem {
public:
    CursorValueLabel(const QColor& signalColor, const AppTheme& theme, QGraphicsItem* parent)
        : QGraphicsSimpleTextItem(parent), signalColor_(signalColor) {
        SetTheme(theme);
        setPen(QPen(Qt::NoPen));
        QFont compact = font();
        compact.setPointSizeF(9);
        compact.setWeight(QFont::Normal);
        setFont(compact);
    }

    void SetTheme(const AppTheme& theme) {
        setBrush(ReadoutTextColor(theme));
        background_ = ReadoutBackgroundColor(theme);
        update();
    }

    QRectF boundingRect() const override {
        return QGraphicsSimpleTextItem::boundingRect().adjusted(-8, -2, 4, 2);
    }

    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option,
               QWidget* widget) override {
        painter->save();
        painter->setPen(Qt::NoPen);
        painter->setBrush(background_);
        painter->drawRoundedRect(boundingRect(), 3, 3);
        // Keep the association with the curve without coloring the numbers.
        const QRectF rect = boundingRect();
        painter->setBrush(signalColor_);
        painter->drawRoundedRect(QRectF(rect.left() + 1, rect.top() + 2, 4, rect.height() - 4), 2, 2);
        painter->restore();
        QGraphicsSimpleTextItem::paint(painter, option, widget);
    }

private:
    QColor signalColor_;
    QColor background_;
};

}  // namespace

SignalChartView::SignalChartView(QWidget* parent) : QChartView(parent) {
    setFrameShape(QFrame::NoFrame);
    closeButton_ = new QToolButton(viewport());
    closeButton_->setObjectName("closeSignalPlot");
    closeButton_->setText(QStringLiteral("×"));
    closeButton_->setFixedSize(22, 22);
    closeButton_->setAutoRaise(true);
    closeButton_->setToolTip(tr("关闭子图"));
    closeButton_->setAccessibleName(tr("关闭子图"));
    connect(closeButton_, &QToolButton::clicked, this, [this] {
        emit HideSignalsRequested(seriesIndices_);
    }, Qt::QueuedConnection);
    mousePositionLabel_ = new QLabel(viewport());
    mousePositionLabel_->setObjectName("chartMousePosition");
    mousePositionLabel_->setAttribute(Qt::WA_TransparentForMouseEvents);
    mousePositionLabel_->setStyleSheet(BuildReadoutStyleSheet(theme_));
    mousePositionLabel_->hide();
    // A plain tooltip window has no QToolTip timeout: it lives until hover ends.
    guidePopup_ = new QLabel(this, Qt::ToolTip | Qt::FramelessWindowHint
                                  | Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus);
    guidePopup_->setObjectName(QStringLiteral("guideHoverPopup"));
    guidePopup_->setTextFormat(Qt::PlainText);
    guidePopup_->setAttribute(Qt::WA_TransparentForMouseEvents);
    guidePopup_->setAttribute(Qt::WA_ShowWithoutActivating);
    guidePopup_->setStyleSheet(BuildReadoutStyleSheet(theme_));
    connect(qApp, &QGuiApplication::applicationStateChanged, this,
            [this](Qt::ApplicationState state) {
        if (state != Qt::ApplicationActive) HideGuideTooltip();
    });
    setRenderHint(QPainter::Antialiasing);
    // Moving dashed overlays and child readouts must repaint the old pixels too.
    // Coalesce repaint requests at the viewport level rather than relying on
    // narrow scene dirty rectangles (which can leave trails on some backends).
    setViewportUpdateMode(QGraphicsView::FullViewportUpdate);
    setAcceptDrops(true);
    setContextMenuPolicy(Qt::DefaultContextMenu);
    setMouseTracking(true);
    if (viewport()) {
        viewport()->setAcceptDrops(true);
        viewport()->setMouseTracking(true);
    }
}

void SignalChartView::SetTheme(const AppTheme& theme) {
    theme_ = theme;
    SetViewIndex(viewIndex_);
    ScheduleGuideReadouts();
    ApplyPlotGridStyle(chart(), denseGrid_, theme_);
    setBackgroundBrush(theme_.canvasBackground);
    mousePositionLabel_->setStyleSheet(BuildReadoutStyleSheet(theme_));
    guidePopup_->setStyleSheet(BuildReadoutStyleSheet(theme_));
    for (auto* label : valueLabels_)
        if (auto* readout = dynamic_cast<CursorValueLabel*>(label)) readout->SetTheme(theme_);
    for (auto* point : cursorSamples_) point->setPen(QPen(ReadoutBackgroundColor(theme_), 1));
    if (auto* readout = dynamic_cast<CursorValueLabel*>(extremaLabel_)) readout->SetTheme(theme_);
}

void SignalChartView::SetViewIndex(int index) {
    viewIndex_ = index;
    if (!chart()) return;
    const bool even = index % 2 == 0;
    chart()->setBackgroundBrush(even ? theme_.chartBackgroundEven : theme_.chartBackgroundOdd);
    chart()->setBackgroundPen(QPen(Qt::NoPen));
    chart()->setPlotAreaBackgroundBrush(even ? theme_.plotBackgroundEven : theme_.plotBackgroundOdd);
}

void SignalChartView::Configure(const QString& title,
                               const QString& unit,
                               const QString& timeUnit,
                               bool showLegend,
                               const QVector<QColor>& palette,
                               const QVector<int>& seriesIndices,
                               const QVector<QVector<QPointF>>& seriesSamples,
                               const QVector<pat::Series>* sourceSeries,
                               double minY,
                               double maxY,
                               double minX,
                               double maxX,
                               int viewIndex) {
    HideGuideTooltip();
    seriesIndices_ = seriesIndices;
    infoPositions_.clear();
    draggingInfo_ = nullptr;
    cursorBlocksDetached_ = false;
    extremaLabel_ = nullptr;
    extremaLines_.clear();
    sourceSeries_ = sourceSeries;
    displaySources_.clear();
    displayTransforms_.clear();
    for (int dataIndex : seriesIndices) {
        displaySources_.append(sourceSeries_ && dataIndex >= 0 && dataIndex < sourceSeries_->size()
                                   ? &sourceSeries_->at(dataIndex)
                                   : nullptr);
        displayTransforms_.append(pat::DisplayTransform{});
    }
    viewIndex_ = viewIndex;
    autoMinY_ = minY; autoMaxY_ = maxY; yZoom_ = 1.0;

    auto* chart = new QChart();
    chart->setCacheMode(QGraphicsItem::NoCache);
    chart->setTitle(QString());
    chart->setBackgroundRoundness(0.0);
    chart->setPlotAreaBackgroundVisible(true);
    chart->setTitleBrush(QBrush(theme_.axisText));
    auto* legend = chart->legend();
    legend->hide();
    QFont titleFont = chart->titleFont();
    if (titleFont.pointSize() > 0) {
        titleFont.setPointSize(std::max(9, titleFont.pointSize() - 1));
        chart->setTitleFont(titleFont);
    }
    chart->setMargins(QMargins(4, 0, 4, 0));

    series_.clear();
    segmentSeries_.clear();
    for (int i = 0; i < seriesIndices.size(); ++i) {
        auto* line = new QLineSeries(chart);
        const int colorIndex = palette.isEmpty() ? 0 : (i % palette.size());
        QPen pen(palette.isEmpty() ? Qt::white : palette[colorIndex]);
        pen.setWidthF(theme_.seriesLineWidth);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        line->setPen(pen);
        const int dataIndex = seriesIndices[i];
        if (sourceSeries_ && dataIndex >= 0 && dataIndex < sourceSeries_->size()) {
            const auto& data = sourceSeries_->at(dataIndex);
            line->setName(data.unit.isEmpty() ? data.name : QStringLiteral("%1 (%2)").arg(data.name, data.unit));
        } else {
            line->setName(title);
        }
        chart->addSeries(line);
        series_.append(line);
        segmentSeries_.append(QVector<QLineSeries*>{line});
    }

    auto* axisX = new QValueAxis(chart);
    axisX->setTitleText(timeUnit);
    axisX->setRange(minX, maxX);
    axisX->setTitleBrush(QBrush(theme_.axisText));
    axisX->setLabelsColor(theme_.axisText);
    axisX->setLinePenColor(theme_.axisLine);
    axisX->setGridLineColor(theme_.gridLine);
    chart->addAxis(axisX, Qt::AlignBottom);
    for (auto* line : series_) {
        line->attachAxis(axisX);
    }

    auto* axisY = new CompactValueAxis(chart);
    axisY->SetStableLabelWidth();
    axisY->setRange(minY, maxY);
    axisY->setTickCount(3);
    axisY->setTitleBrush(QBrush(theme_.axisText));
    axisY->setLabelsColor(theme_.axisText);
    axisY->setLinePenColor(theme_.axisLine);
    axisY->setGridLineColor(theme_.gridLine);
    chart->addAxis(axisY, Qt::AlignLeft);
    for (auto* line : series_) {
        line->attachAxis(axisY);
    }

    setChart(chart);
    SetViewIndex(viewIndex);
    ApplyPlotGridStyle(chart, denseGrid_, theme_);
    connect(chart, &QGraphicsWidget::geometryChanged, this, &SignalChartView::SchedulePlotLayout);
    connect(chart, &QChart::plotAreaChanged, this, [this](const QRectF&) {
        ApplyPlotGridStyle(this->chart(), denseGrid_, theme_);
        UpdateHeaderLayout();
        UpdateZeroLine();
        UpdateGuides();
    });

    headerTitleText_ = title.trimmed();
    headerDescText_ = unit.trimmed();
    headerTitle_ = new QGraphicsSimpleTextItem(chart);
    headerDesc_ = new QGraphicsSimpleTextItem(chart);
    emptyMessage_ = new QGraphicsSimpleTextItem(chart);
    emptyMessage_->setBrush(QBrush(theme_.axisText));
    emptyMessage_->setZValue(900);
    emptyMessage_->hide();
    QFont headerFont = chart->titleFont();
    if (headerFont.pointSize() > 0) {
        const int boosted = std::max(14, headerFont.pointSize() + 3);
        const int reduced = std::max(8, static_cast<int>(std::round(boosted * 0.5)));
        headerFont.setPointSize(std::max(11, static_cast<int>(std::round(reduced * 1.3))));
    } else if (headerFont.pixelSize() > 0) {
        const int boosted = std::max(16, headerFont.pixelSize() + 3);
        const int reduced = std::max(10, static_cast<int>(std::round(boosted * 0.5)));
        headerFont.setPixelSize(std::max(13, static_cast<int>(std::round(reduced * 1.3))));
    }
    headerTitle_->setFont(headerFont);
    headerDesc_->setFont(headerFont);
    headerTitle_->setBrush(QBrush(theme_.axisText));
    headerDesc_->setBrush(QBrush(theme_.axisText));
    headerTitle_->setZValue(900);
    headerDesc_->setZValue(900);
    legendPanel_ = nullptr;
    legendLabels_.clear();
    legendSwatches_.clear();
    if (showLegend) {
        legendPanel_ = new QGraphicsRectItem(chart);
        legendPanel_->setData(0, QStringLiteral("signalLegend"));
        legendPanel_->setBrush(theme_.legendBackground);
        legendPanel_->setPen(QPen(theme_.legendBorder));
        legendPanel_->setZValue(999);
        // Include one extra row for an overflow summary on short canvases.
        for (int i = 0; i <= series_.size(); ++i) {
            auto* label = new QGraphicsSimpleTextItem(legendPanel_);
            label->setData(0, QStringLiteral("legendLabel"));
            label->setBrush(theme_.axisText);
            legendLabels_.append(label);
            legendSwatches_.append(new QGraphicsLineItem(legendPanel_));
        }
    }
    UpdateHeaderLayout();

    if (!crosshair_) {
        crosshair_ = new QGraphicsLineItem();
        crosshair_->setData(0, QStringLiteral("cursorCrosshair"));
        QPen cursorPen(theme_.cursorLine);
        cursorPen.setStyle(Qt::DashLine);
        crosshair_->setPen(cursorPen);
        crosshair_->setZValue(990);
        crosshair_->setVisible(false);
        chart->scene()->addItem(crosshair_);
    }
    crosshair_->setParentItem(chart);

    if (!zeroLine_) {
        zeroLine_ = new QGraphicsLineItem();
        QPen assistPen(theme_.zeroLine);
        assistPen.setStyle(Qt::DashLine);
        zeroLine_->setPen(assistPen);
        zeroLine_->setZValue(500);
        zeroLine_->setVisible(true);
        chart->scene()->addItem(zeroLine_);
    }
    zeroLine_->setParentItem(chart);

    valueLabels_.clear();
    cursorSamples_.clear();
    for (int i = 0; i < series_.size(); ++i) {
        const QColor labelColor = series_.value(i)
            ? series_[i]->pen().color() : theme_.cursorValue;
        auto* label = new CursorValueLabel(labelColor, theme_, chart);
        label->setZValue(1001 + i);
        label->setVisible(false);
        valueLabels_.append(label);
        if (series_.size() > 1) {
            auto* point = new QGraphicsEllipseItem(-3, -3, 6, 6, chart);
            point->setBrush(labelColor);
            point->setPen(QPen(ReadoutBackgroundColor(theme_), 1));
            point->setZValue(1000);
            point->hide();
            cursorSamples_.append(point);
        }
    }

    if (!rubberBand_) {
        rubberBand_ = new QRubberBand(QRubberBand::Rectangle, viewport());
        rubberBand_->hide();
    }

    UpdateZeroLine();
    UpdateAlignedPlotArea();
    SetSeriesSamples(seriesSamples);
}

void SignalChartView::SetSeriesSamples(const QVector<QVector<QPointF>>& seriesSamples) {
    ScheduleGuideReadouts();
    bool hasFinite = false;
    for (int i = 0; i < series_.size() && i < seriesSamples.size(); ++i) {
        if (series_[i]) {
            // Qt Charts cannot reliably render NaN vertices. Preserve gaps using
            // separate finite paths instead of submitting invalid coordinates.
            QVector<QVector<QPointF>> runs;
            QVector<QPointF> run;
            for (const auto& point : seriesSamples[i]) {
                if (std::isfinite(point.x()) && std::isfinite(point.y())) run.append(point);
                else if (!run.isEmpty()) { runs.append(run); run.clear(); }
            }
            if (!run.isEmpty()) runs.append(run);
            auto& paths = segmentSeries_[i];
            while (paths.size() < runs.size()) {
                auto* path = new QLineSeries(chart());
                path->setPen(series_[i]->pen());
                chart()->addSeries(path);
                for (auto* axis : series_[i]->attachedAxes()) path->attachAxis(axis);
                paths.append(path);
            }
            for (int j = 0; j < paths.size(); ++j) {
                paths[j]->replace(j < runs.size() ? runs[j] : QVector<QPointF>{});
                paths[j]->setVisible(j == 0 || j < runs.size());
                paths[j]->setPointsVisible(j < runs.size() && runs[j].size() == 1);
            }
            const auto finiteCount = std::count_if(seriesSamples[i].begin(), seriesSamples[i].end(),
                [](const QPointF& point) { return std::isfinite(point.x()) && std::isfinite(point.y()); });
            hasFinite = hasFinite || finiteCount > 0;
        }
    }
    if (emptyMessage_) {
        const bool derived = std::any_of(seriesIndices_.begin(), seriesIndices_.end(),
            [](int index) { return index < 0; });
        emptyMessage_->setText(derived ? tr("当前区间无有效运算值\n请检查时间重叠、对齐方式或分母")
                                       : tr("当前时间区间无有效采样"));
        emptyMessage_->setVisible(!hasFinite);
        UpdateHeaderLayout();
    }
}

void SignalChartView::SetDisplaySources(const QVector<const pat::Series*>& sources,
                                        const QVector<pat::DisplayTransform>& transforms) {
    ScheduleGuideReadouts();
    displaySources_ = sources;
    displayTransforms_ = transforms;
    while (displayTransforms_.size() < displaySources_.size()) {
        displayTransforms_.append(pat::DisplayTransform{});
    }
    QStringList compactNames;
    compactNames.reserve(displaySources_.size());
    const bool compactLegendLabels = displaySources_.size() > 1;
    QString commonUnit;
    bool unitInitialized = false;
    bool sameUnit = true;
    for (const auto* source : displaySources_) {
        if (!source) {
            compactNames.append(QString());
            continue;
        }
        const int separator = compactLegendLabels
            ? source->name.lastIndexOf(QStringLiteral(" - ")) : -1;
        compactNames.append(separator >= 0 ? source->name.mid(separator + 3) : source->name);
        if (!unitInitialized) {
            commonUnit = source->unit;
            unitInitialized = true;
        } else if (source->unit != commonUnit) {
            sameUnit = false;
        }
    }

    for (int i = 0; i < series_.size() && i < displaySources_.size(); ++i) {
        const auto* source = displaySources_[i];
        if (!series_[i] || !source) continue;
        QString displayName = compactNames.value(i);
        if (compactNames.count(displayName) > 1) displayName = source->name;
        QString label = (compactLegendLabels && sameUnit) || source->unit.isEmpty()
            ? displayName : tr("%1 (%2)").arg(displayName, source->unit);
        const auto transform = displayTransforms_.value(i);
        if (!transform.IsIdentity()) {
            label += tr(" [×%1, %2%3]")
                         .arg(transform.scale, 0, 'g', 8)
                         .arg(transform.offset >= 0.0 ? QStringLiteral("+") : QString())
                         .arg(transform.offset, 0, 'g', 8);
        }
        series_[i]->setName(label);
    }
    if (displaySources_.size() == 1 && displaySources_.first()
        && !displayTransforms_.value(0).IsIdentity()) {
        const auto transform = displayTransforms_.value(0);
        headerDescText_ = tr("%1  显示值=解析值×%2%3%4")
                              .arg(displaySources_.first()->unit)
                              .arg(transform.scale, 0, 'g', 8)
                              .arg(transform.offset >= 0.0 ? QStringLiteral("+") : QString())
                              .arg(transform.offset, 0, 'g', 8);
    }
    UpdateHeaderLayout();
}

QVector<GuideLine> SignalChartView::GuideLines() const {
    QVector<GuideLine> result;
    result.reserve(guides_.size());
    for (const auto& visual : guides_) result.append(visual.guide);
    return result;
}

void SignalChartView::SetGuideLines(const QVector<GuideLine>& guides) {
    const QSignalBlocker blocker(this);
    HideGuideTooltip();
    draggingGuide_ = -1;
    for (const auto& visual : guides_) {
        delete visual.item;
        delete visual.outline;
        delete visual.readout;
    }
    guides_.clear();
    for (const auto& guide : guides) AddGuide(guide.orientation, guide.value);
}

void SignalChartView::SetRangeContext(const ChartRangeContext& context) {
    rangeContext_ = context;
    ScheduleGuideReadouts();
}

void SignalChartView::SetXAxisRange(double minX, double maxX) {
    HideGuideTooltip();
    if (!chart() || series_.isEmpty()) return;
    auto* axisX = qobject_cast<QValueAxis*>(chart()->axes(Qt::Horizontal, series_.first()).value(0));
    if (!axisX) return;
    axisX->setRange(minX, maxX);
    UpdateZeroLine();
    UpdateHeaderLayout();
    UpdateGuides();
}

void SignalChartView::SetYAxisRange(double minY, double maxY) {
    HideGuideTooltip();
    if (!chart() || series_.isEmpty()) return;
    auto* axisY = qobject_cast<QValueAxis*>(chart()->axes(Qt::Vertical, series_.first()).value(0));
    if (!axisY) return;
    autoMinY_ = minY; autoMaxY_ = maxY;
    const double center = minY * .5 + maxY * .5 + yPanOffset_;
    const double half = (maxY * .5 - minY * .5) * yZoom_;
    if (std::isfinite(center - half) && std::isfinite(center + half) && half > 0)
        axisY->setRange(center - half, center + half);
    UpdateAlignedPlotArea();
    UpdateZeroLine();
    UpdateHeaderLayout();
    UpdateGuides();
}

void SignalChartView::ZoomY(double factor) {
    yZoom_ = std::clamp(yZoom_ * factor, 0.001, 1000.0);
    SetYAxisRange(autoMinY_, autoMaxY_);
    emit AxisLayoutChanged();
}

void SignalChartView::ResetYZoom() {
    yZoom_ = 1.0;
    yPanOffset_ = 0.0;
    SetYAxisRange(autoMinY_, autoMaxY_);
    emit AxisLayoutChanged();
}

void SignalChartView::mouseDoubleClickEvent(QMouseEvent* event) {
    if (InfoBlockAt(event->position().toPoint())) { event->accept(); return; }
    if (event->button() == Qt::LeftButton) {
        rubberActive_ = false; reorderArmed_ = false;
        if (rubberBand_) rubberBand_->hide();
        emit FocusRequested(); event->accept();
    }
    else QChartView::mouseDoubleClickEvent(event);
}

void SignalChartView::SetCursorX(double cursorX) {
    cursorActive_ = true;
    UpdateCursor(cursorX);
    viewport()->update();
}

void SignalChartView::HideCursor() {
    for (auto* point : cursorSamples_) point->hide();
    if (crosshair_) crosshair_->setVisible(false);
    for (auto* label : valueLabels_) {
        if (label) label->setVisible(false);
    }
    cursorActive_ = false;
    LayoutGuideReadouts();
    mousePositionLabel_->hide();
    viewport()->update();
}

void SignalChartView::SetXAxisVisible(bool visible) {
    xAxisVisible_ = visible;
    if (!chart() || series_.isEmpty()) return;
    auto* axis = qobject_cast<QValueAxis*>(chart()->axes(Qt::Horizontal, series_.first()).value(0));
    if (!axis) return;
    axis->setVisible(visible);
    axis->setLabelsVisible(visible);
    axis->setLineVisible(visible);
    axis->setTitleVisible(false);
    UpdateAlignedPlotArea();
}

void SignalChartView::SetPlotLeftMargin(qreal margin) {
    if (qFuzzyCompare(plotLeftMargin_, margin)) return;
    plotLeftMargin_ = margin;
    UpdateAlignedPlotArea();
}

qreal SignalChartView::YLabelWidth() const {
    if (!chart() || series_.isEmpty()) return 0.0;
    auto* axis = qobject_cast<QValueAxis*>(chart()->axes(Qt::Vertical, series_.first()).value(0));
    if (!axis) return 0.0;
    if (auto* compact = dynamic_cast<CompactValueAxis*>(axis)) return compact->LabelWidth();
    const QFontMetricsF metrics(axis->labelsFont());
    const QByteArray labelFormat = axis->labelFormat().toLatin1();
    return std::max(metrics.horizontalAdvance(QString::asprintf(labelFormat.constData(), axis->min())),
                    metrics.horizontalAdvance(QString::asprintf(labelFormat.constData(), axis->max())));
}

void SignalChartView::mouseMoveEvent(QMouseEvent* event) {
    if (middlePanning_) {
        if (!(event->buttons() & Qt::MiddleButton)) { middlePanning_ = false; unsetCursor(); return; }
        const QPoint delta = event->position().toPoint() - panLastPos_;
        panLastPos_ = event->position().toPoint();
        const auto area = chart()->plotArea();
        auto* x = qobject_cast<QValueAxis*>(chart()->axes(Qt::Horizontal).value(0));
        auto* y = qobject_cast<QValueAxis*>(chart()->axes(Qt::Vertical).value(0));
        if (x && y && area.width() > 0 && area.height() > 0) {
            const double dx = -delta.x() * (x->max() - x->min()) / area.width();
            const double offset = yPanOffset_ + delta.y() * (y->max() - y->min()) / area.height();
            if (std::isfinite(offset)) yPanOffset_ = offset;
            SetYAxisRange(autoMinY_, autoMaxY_);
            emit XRangeRequested(x->min() + dx, x->max() + dx);
        }
        event->accept(); return;
    }
    if (chart() && !series_.isEmpty()) {
        const QPointF point = chart()->mapFromScene(mapToScene(event->position().toPoint()));
        const bool inside = chart()->plotArea().contains(point);
        mousePositionLabel_->setVisible(inside);
        if (inside) {
            const QPointF value = MapToValue(event->position().toPoint());
            mousePositionLabel_->setText(tr("鼠标坐标（非采样）X: %1  Y: %2").arg(QString::number(value.x(), 'g', 10), QString::number(value.y(), 'g', 10)));
            mousePositionLabel_->adjustSize();
            const QPoint anchor = mapFromScene(chart()->mapToScene(chart()->plotArea().bottomRight()));
            mousePositionLabel_->move(std::max(0, anchor.x() - mousePositionLabel_->width() - 4), std::max(0, anchor.y() - mousePositionLabel_->height() - 4));
            mousePositionLabel_->raise();
        }
    }
    if (draggingInfo_ && (event->buttons() & Qt::LeftButton)) {
        const QRectF area = chart()->plotArea().adjusted(4, 4, -4, -4);
        const QPointF target = chart()->mapFromScene(mapToScene(event->position().toPoint())) - infoDragOffset_;
        const double width = std::max(1.0, area.width());
        const double height = std::max(1.0, area.height());
        infoPositions_[draggingInfo_] = QPointF(std::clamp((target.x() - area.left()) / width, 0.0, 1.0),
                                               std::clamp((target.y() - area.top()) / height, 0.0, 1.0));
        PlaceInfoBlocks();
        LayoutGuideReadouts();
        event->accept();
        return;
    }
    if (!(event->buttons() & Qt::LeftButton) && InfoBlockAt(event->position().toPoint())) {
        setCursor(Qt::OpenHandCursor);
        HideGuideTooltip();
        return; // Freeze the hovered reading so it remains easy to grab.
    }
    if (draggingGuide_ >= 0 && draggingGuide_ < guides_.size()
        && (event->buttons() & Qt::LeftButton)) {
        const QPointF point = MapToValue(event->position().toPoint());
        auto& guide = guides_[draggingGuide_].guide;
        if (guide.orientation == GuideOrientation::Horizontal) {
            auto* axis = qobject_cast<QValueAxis*>(chart()->axes(Qt::Vertical, series_.first()).value(0));
            if (axis) guide.value = std::clamp(point.y(), axis->min(), axis->max());
        } else {
            auto* axis = qobject_cast<QValueAxis*>(chart()->axes(Qt::Horizontal, series_.first()).value(0));
            if (axis) guide.value = std::clamp(point.x(), axis->min(), axis->max());
        }
        UpdateGuides();
        emit GuidesEdited();
        emit CursorMoved(MapToValue(event->position().toPoint()).x());
        HideGuideTooltip();
        return;
    }

    if (reorderArmed_ && (event->buttons() & Qt::LeftButton)) {
        const QPoint viewPos = event->position().toPoint();
        if ((viewPos - reorderStartPos_).manhattanLength() >= QApplication::startDragDistance()) {
            StartReorderDrag();
            reorderArmed_ = false;
            return;
        }
    }

    if (panning_ && (event->buttons() & Qt::LeftButton)) {
        const QPoint viewPos = event->position().toPoint();
        const double span = rangeContext_.hasCurrentRange ? (rangeContext_.currentMaxX - rangeContext_.currentMinX)
                                                          : (rangeContext_.globalMaxX - rangeContext_.globalMinX);
        const QRectF plotArea = chart() ? chart()->plotArea() : QRectF();
        if (!plotArea.isEmpty() && span > 0.0) {
            const double dx = static_cast<double>(viewPos.x() - panLastPos_.x());
            const double deltaValue = dx / plotArea.width() * span;
            const double minX = (rangeContext_.hasCurrentRange ? rangeContext_.currentMinX : rangeContext_.globalMinX) - deltaValue;
            const double maxX = (rangeContext_.hasCurrentRange ? rangeContext_.currentMaxX : rangeContext_.globalMaxX) - deltaValue;
            emit XRangeRequested(minX, maxX);
            panLastPos_ = viewPos;
        }
        return;
    }

    if (rubberActive_ && (event->buttons() & Qt::LeftButton) && rubberBand_) {
        const QPoint currentPos = event->position().toPoint();
        const QRect rect(rubberOrigin_, currentPos);
        const QRect normalized = rect.normalized();
        if (!rubberShown_ && (normalized.width() + normalized.height()) >= QApplication::startDragDistance()) {
            rubberShown_ = true;
            rubberBand_->show();
        }
        if (rubberShown_) rubberBand_->setGeometry(normalized);
        return;
    }

    if (!series_.isEmpty() && chart()) {
        const QPoint viewPos = event->position().toPoint();
        if (!chart()->plotArea().contains(chart()->mapFromScene(mapToScene(viewPos)))) {
            HideCursor();
            HideGuideTooltip();
            unsetCursor();
            emit CursorLeft();
            return;
        }
        const QPointF plotPoint = MapToValue(viewPos);
        const double minX = rangeContext_.hasCurrentRange ? rangeContext_.currentMinX : rangeContext_.globalMinX;
        const double maxX = rangeContext_.hasCurrentRange ? rangeContext_.currentMaxX : rangeContext_.globalMaxX;
        const double cursorX = std::clamp(plotPoint.x(), minX, maxX);
        emit CursorMoved(cursorX);
        const int guideIndex = GuideAt(viewPos);
        if (guideIndex >= 0) {
            setCursor(Qt::SizeAllCursor);
            ShowGuideTooltip(guideIndex, event->globalPosition().toPoint());
            return;
        }
        unsetCursor();
        HideGuideTooltip();
    }
}

void SignalChartView::mousePressEvent(QMouseEvent* event) {
    HideGuideTooltip();
    if (event->button() == Qt::MiddleButton && chart() && !series_.isEmpty()
        && chart()->plotArea().contains(chart()->mapFromScene(mapToScene(event->position().toPoint())))) {
        middlePanning_ = true;
        panLastPos_ = event->position().toPoint();
        HideCursor(); emit CursorLeft();
        setCursor(Qt::ClosedHandCursor);
        event->accept(); return;
    }
    if (event->button() != Qt::LeftButton || !chart()) return;

    const QPoint viewPos = event->position().toPoint();
    if (auto* block = InfoBlockAt(viewPos)) {
        draggingInfo_ = block;
        infoDragOffset_ = chart()->mapFromScene(mapToScene(viewPos)) - block->mapRectToParent(block->boundingRect()).topLeft();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    const int guideIndex = GuideAt(viewPos);
    if (guideIndex >= 0) {
        draggingGuide_ = guideIndex;
        return;
    }
    const QPointF chartPos = chart()->mapFromScene(mapToScene(viewPos));
    const QRectF plot = chart()->plotArea();
    if (!series_.isEmpty() && chartPos.x() >= plot.left() && chartPos.x() <= plot.right()
        && chartPos.y() > plot.bottom() && chartPos.y() <= chart()->size().height()) {
        auto* axis = qobject_cast<QValueAxis*>(chart()->axes(Qt::Vertical, series_.first()).value(0));
        if (axis) {
            AddGuide(GuideOrientation::Horizontal, axis->min());
            draggingGuide_ = guides_.size() - 1;
            return;
        }
    }
    if (!series_.isEmpty() && chartPos.y() >= plot.top() && chartPos.y() <= plot.bottom()
        && chartPos.x() < plot.left() && chartPos.x() >= 0) {
        auto* axis = qobject_cast<QValueAxis*>(chart()->axes(Qt::Horizontal, series_.first()).value(0));
        if (axis) {
            AddGuide(GuideOrientation::Vertical, axis->min());
            draggingGuide_ = guides_.size() - 1;
            return;
        }
    }
    if (IsHeaderDragZone(viewPos)) {
        reorderArmed_ = true;
        reorderGrip_ = chartPos.x() >= plot.left() && chartPos.x() < plot.left() + 24.0;
        reorderStartPos_ = viewPos;
        return;
    }

    if (event->modifiers() & Qt::AltModifier) {
        panning_ = true;
        panLastPos_ = viewPos;
        return;
    }

    if (rubberBand_) {
        rubberActive_ = true;
        rubberShown_ = false;
        rubberOrigin_ = viewPos;
        rubberBand_->setGeometry(QRect(rubberOrigin_, QSize()));
        rubberBand_->hide();
        emit CursorLeft();
    }
}

void SignalChartView::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::MiddleButton) {
        middlePanning_ = false; unsetCursor(); event->accept(); return;
    }
    if (event->button() == Qt::LeftButton) {
        if (chart() && !chart()->plotArea().contains(chart()->mapFromScene(mapToScene(event->position().toPoint())))) {
            HideCursor();
            emit CursorLeft();
        }
        if (draggingInfo_) {
            draggingInfo_ = nullptr;
            setCursor(Qt::OpenHandCursor);
            event->accept();
            return;
        }
        if (draggingGuide_ >= 0) {
            draggingGuide_ = -1;
            return;
        }
        reorderArmed_ = false;
        panning_ = false;

        if (rubberActive_ && rubberBand_) {
            rubberBand_->hide();
            const bool didShow = rubberShown_;
            rubberActive_ = false;
            rubberShown_ = false;

            if (didShow && chart() && !series_.isEmpty()) {
                const QPoint currentPos = event->position().toPoint();
                QRect rect(rubberOrigin_, currentPos);
                rect = rect.normalized();
                if (rect.width() >= 6) {
                    const QPointF topLeft = mapToScene(rect.topLeft());
                    const QPointF bottomRight = mapToScene(rect.bottomRight());
                    const QPointF chartTopLeft = chart()->mapFromScene(topLeft);
                    const QPointF chartBottomRight = chart()->mapFromScene(bottomRight);
                    const QPointF p1 = chart()->mapToValue(chartTopLeft, series_.first());
                    const QPointF p2 = chart()->mapToValue(chartBottomRight, series_.first());
                    const double minX = std::min(p1.x(), p2.x());
                    const double maxX = std::max(p1.x(), p2.x());
                    emit XRangeRequested(minX, maxX);
                }
            }
        }
    }
}

void SignalChartView::wheelEvent(QWheelEvent* event) {
    if (!chart() || series_.isEmpty()) return;

    const double currentMin = rangeContext_.hasCurrentRange ? rangeContext_.currentMinX : rangeContext_.globalMinX;
    const double currentMax = rangeContext_.hasCurrentRange ? rangeContext_.currentMaxX : rangeContext_.globalMaxX;
    if (currentMax <= currentMin) return;

    const double delta = static_cast<double>(event->angleDelta().y());
    if (delta == 0.0) return;
    const double zoomFactor = delta > 0.0 ? 0.8 : 1.25;
    if (event->modifiers() & Qt::ControlModifier) {
        ZoomY(zoomFactor);
        event->accept();
        return;
    }

    const QPoint viewPos = event->position().toPoint();
    const QPointF plotPoint = MapToValue(viewPos);
    const double centerX = plotPoint.x();
    const double leftSpan = centerX - currentMin;
    const double rightSpan = currentMax - centerX;
    const double newMin = centerX - leftSpan * zoomFactor;
    const double newMax = centerX + rightSpan * zoomFactor;

    emit XRangeRequested(newMin, newMax);
    event->accept();
}

void SignalChartView::leaveEvent(QEvent* event) {
    mousePositionLabel_->hide();
    if (draggingInfo_) { event->accept(); return; }
    Q_UNUSED(event)
    HideGuideTooltip();
    HideCursor();
    unsetCursor();
    emit CursorLeft();
}

void SignalChartView::hideEvent(QHideEvent* event) {
    middlePanning_ = false;
    unsetCursor();
    HideGuideTooltip();
    HideCursor();
    QChartView::hideEvent(event);
}

bool SignalChartView::viewportEvent(QEvent* event) {
    if (event && event->type() == QEvent::ContextMenu) {
        auto* ctx = static_cast<QContextMenuEvent*>(event);
        contextMenuEvent(ctx);
        return true;
    }
    return QChartView::viewportEvent(event);
}

void SignalChartView::resizeEvent(QResizeEvent* event) {
    QChartView::resizeEvent(event);
    UpdateAlignedPlotArea();
    UpdateHeaderLayout();
    UpdateZeroLine();
    UpdateGuides();
    SchedulePlotLayout();
}

void SignalChartView::SchedulePlotLayout() {
    if (plotLayoutPending_ || updatingPlotLayout_) return;
    plotLayoutPending_ = true;
    QTimer::singleShot(0, this, [this] {
        plotLayoutPending_ = false;
        UpdateAlignedPlotArea();
        viewport()->update();
    });
}

void SignalChartView::UpdateAlignedPlotArea() {
    if (!chart() || series_.isEmpty() || updatingPlotLayout_) return;
    updatingPlotLayout_ = true;
    // Explicit common plot coordinates avoid Qt's per-chart label/endpoint layout drift.
    const qreal left = std::min(plotLeftMargin_, chart()->size().width() * .45);
    auto* axis = chart()->axes(Qt::Horizontal).value(0);
    const qreal bottom = axis && axis->isVisible() ? 34.0 : 10.0;
    constexpr qreal top = 8.0;
    const QRectF target(left, top, std::max(1.0, chart()->size().width() - left - 28.0),
                        std::max(1.0, chart()->size().height() - top - bottom));
    // A fixed plot rectangle can leave Qt's background and axis layout cached at
    // the old size even while the series domain has already changed. Reset the
    // layout first, then commit the shared rectangle for every chart component.
    chart()->setPlotArea(QRectF());
    chart()->layout()->invalidate();
    chart()->layout()->activate();
    chart()->setPlotArea(target);
    chart()->layout()->invalidate();
    chart()->layout()->activate();
    UpdateGuides();
    UpdateHeaderLayout();
    UpdateZeroLine();
    updatingPlotLayout_ = false;
}

void SignalChartView::InputGuidePosition(GuideOrientation orientation, double initial, int index) {
    bool ok = false;
    const QString text = QInputDialog::getText(this, tr("设置辅助线位置"),
        orientation == GuideOrientation::Horizontal
            ? tr("Y 坐标（当前纵轴单位，支持科学计数法；超出视野仍保留）：")
            : tr("X 坐标（当前横轴单位，支持科学计数法；垂线同步所有子图）："),
        QLineEdit::Normal, QString::number(initial, 'g', 17), &ok);
    if (!ok) return;
    const double value = text.trimmed().toDouble(&ok);
    if (!ok || !std::isfinite(value)) {
        QMessageBox::warning(this, tr("无效位置"), tr("请输入有限数值，例如 12.5 或 1.25e3。"));
        return;
    }
    if (index < 0) AddGuide(orientation, value);
    else if (index < guides_.size()) {
        guides_[index].guide.value = value;
        UpdateGuides(); emit GuidesEdited();
    }
}

void SignalChartView::AddGuide(GuideOrientation orientation, double value) {
    if (!chart() || series_.isEmpty()) return;
    auto* outline = new QGraphicsLineItem(chart());
    QPen outlinePen(theme_.guideOutline);
    outlinePen.setWidthF(theme_.guideLineWidth + 1.0);
    outlinePen.setCosmetic(true);
    outline->setPen(outlinePen);
    outline->setZValue(959);
    auto* item = new QGraphicsLineItem(chart());
    QPen pen(theme_.guideLine);
    pen.setWidthF(theme_.guideLineWidth);
    pen.setCosmetic(true);
    item->setPen(pen);
    item->setZValue(960);
    auto* readout = new QLabel(viewport());
    readout->setObjectName("guidePersistentReadout");
    readout->setTextFormat(Qt::PlainText);
    readout->setAttribute(Qt::WA_TransparentForMouseEvents);
    readout->hide();
    guides_.append({{orientation, value}, item, outline, readout});
    UpdateGuides();
    emit GuidesEdited();
}

void SignalChartView::UpdateGuides() {
    ScheduleGuideReadouts();
    if (!chart() || series_.isEmpty()) return;
    const QRectF plot = chart()->plotArea();
    auto* axisX = qobject_cast<QValueAxis*>(chart()->axes(Qt::Horizontal, series_.first()).value(0));
    auto* axisY = qobject_cast<QValueAxis*>(chart()->axes(Qt::Vertical, series_.first()).value(0));
    if (!axisX || !axisY || plot.isEmpty()) return;
    for (auto& visual : guides_) {
        if (!visual.item) continue;
        if (visual.guide.orientation == GuideOrientation::Horizontal) {
            const double y = visual.guide.value;
            const bool visible = y >= axisY->min() && y <= axisY->max();
            visual.item->setVisible(visible);
            visual.outline->setVisible(visible);
            if (visible) {
                const qreal py = chart()->mapToPosition(QPointF(axisX->min(), y), series_.first()).y();
                visual.item->setLine(QLineF(plot.left(), py, plot.right(), py));
                visual.outline->setLine(visual.item->line());
            }
        } else {
            const double x = visual.guide.value;
            const bool visible = x >= axisX->min() && x <= axisX->max();
            visual.item->setVisible(visible);
            visual.outline->setVisible(visible);
            if (visible) {
                const qreal px = chart()->mapToPosition(QPointF(x, axisY->min()), series_.first()).x();
                visual.item->setLine(QLineF(px, plot.top(), px, plot.bottom()));
                visual.outline->setLine(visual.item->line());
            }
        }
    }
}

void SignalChartView::SetGuideReadoutsHidden(bool hidden) {
    guideReadoutsHidden_ = hidden;
    HideGuideTooltip();
    for (const auto& visual : guides_) if (visual.readout) visual.readout->hide();
    ScheduleGuideReadouts();
}

void SignalChartView::ScheduleGuideReadouts() {
    if (guideReadoutsPending_) return;
    guideReadoutsPending_ = true;
    QTimer::singleShot(0, this, [this] {
        guideReadoutsPending_ = false;
        UpdateGuideReadouts();
    });
}

void SignalChartView::UpdateGuideReadouts() {
    if (!chart()) return;
    const QRect area = mapFromScene(chart()->mapToScene(chart()->plotArea())).boundingRect()
        .intersected(viewport()->rect()).adjusted(5, 5, -5, -5);
    for (int i = 0; i < guides_.size(); ++i) {
        const auto& visual = guides_[i];
        auto* label = visual.readout;
        if (!label) continue;
        label->hide();
        if (guideReadoutsHidden_ || !visual.item || !visual.item->isVisible()
            || area.width() < 80 || area.height() < 40) continue;
        // Reference readouts use a dashed frame and neutral theme text; live
        // cursor readouts retain their yellow text and signal-color stripe.
        label->setStyleSheet(QStringLiteral("QLabel { color: %1; background: %2; border: 1px dashed %3;"
            " border-radius: 3px; padding: 2px; font-size: 10px; }")
            .arg(theme_.text.name(), theme_.alternateBackground.name(), theme_.border.name()));
        const int rows = std::clamp((area.height() - 12) / std::max(1, label->fontMetrics().lineSpacing()) - 2, 1, 12);
        const QString full = GuideTooltip(i, rows);
        QString text = full;
        text.replace("key=", "k:"); text.replace("val=", "v:");
        QStringList lines = text.split('\n');
        lines[0] = visual.guide.orientation == GuideOrientation::Horizontal
            ? tr("横线 v:%1（几何交点）").arg(visual.guide.value, 0, 'g', 12)
            : tr("纵线 k:%1（最近采样）").arg(visual.guide.value, 0, 'g', 12);
        const int width = std::min(area.width(), 420);
        for (auto& line : lines) line = label->fontMetrics().elidedText(line, Qt::ElideRight, width - 8);
        label->setText(lines.join('\n'));
        label->setProperty("expandedReadoutText", label->text());
        label->setToolTip(full);
        label->adjustSize();
        label->show();
    }
    LayoutGuideReadouts();
}

void SignalChartView::LayoutGuideReadouts() {
    if (!chart() || guideReadoutsHidden_) return;
    const QRect area = mapFromScene(chart()->mapToScene(chart()->plotArea())).boundingRect()
        .intersected(viewport()->rect()).adjusted(5, 5, -5, -5);
    if (area.isEmpty()) return;
    QVector<QRect> cursorRects, placed;
    for (auto* cursor : valueLabels_) {
        if (cursor && cursor->isVisible())
            cursorRects.append(mapFromScene(cursor->sceneBoundingRect()).boundingRect().adjusted(-4, -4, 4, 4));
    }
    for (const auto& visual : guides_) {
        auto* label = visual.readout;
        if (!label || !label->isVisible()) continue;
        const QString expanded = label->property("expandedReadoutText").toString();
        label->setText(expanded); label->adjustSize();
        const QPoint anchor = mapFromScene(chart()->mapToScene(visual.item->line().p1())) + QPoint(6, 6);
        QPoint chosen = area.topLeft();
        const auto choose = [&]() {
            QVector<int> xs{anchor.x(), area.left(), area.right() - label->width() + 1};
            QVector<int> ys{anchor.y(), area.top(), area.bottom() - label->height() + 1};
            for (const auto& rect : cursorRects + placed) {
                xs << rect.right() + 4 << rect.left() - label->width() - 4;
                ys << rect.bottom() + 4 << rect.top() - label->height() - 4;
            }
            qint64 best = std::numeric_limits<qint64>::max();
            bool found = false;
            for (int x : xs) for (int y : ys) {
                const QPoint candidate(std::clamp(x, area.left(), std::max(area.left(), area.right() - label->width() + 1)),
                                       std::clamp(y, area.top(), std::max(area.top(), area.bottom() - label->height() + 1)));
                const QRect box(candidate, label->size());
                if (std::any_of(cursorRects.begin(), cursorRects.end(), [&](const QRect& r) { return r.intersects(box); })) continue;
                qint64 score = (candidate - anchor).manhattanLength();
                for (const auto& r : placed) {
                    const auto overlap = r.intersected(box);
                    score += qint64(overlap.width()) * overlap.height() * 1000;
                }
                if (score < best) { best = score; chosen = candidate; found = true; }
            }
            return found;
        };
        if (!choose()) {
            // Keep a visible reference summary rather than cover live values.
            label->setText(tr("辅助线 %1 · 详情可复制").arg(visual.guide.value, 0, 'g', 8));
            label->adjustSize();
            choose();
        }
        label->move(chosen); label->raise(); placed.append(label->geometry());
    }
    if (closeButton_) closeButton_->raise();
}

int SignalChartView::GuideAt(const QPoint& viewPos) const {
    if (!chart()) return -1;
    const QPointF chartPos = chart()->mapFromScene(mapToScene(viewPos));
    const QRectF plot = chart()->plotArea().adjusted(-6, -6, 6, 6);
    if (!plot.contains(chartPos)) return -1;
    for (int i = guides_.size() - 1; i >= 0; --i) {
        const auto& visual = guides_[i];
        if (!visual.item || !visual.item->isVisible()) continue;
        const QLineF line = visual.item->line();
        const qreal distance = visual.guide.orientation == GuideOrientation::Horizontal
                                   ? std::abs(chartPos.y() - line.y1())
                                   : std::abs(chartPos.x() - line.x1());
        if (distance <= 6.0) return i;
    }
    return -1;
}

QString SignalChartView::GuideTooltip(int index, int maxEntries) const {
    if (index < 0 || index >= guides_.size()) return {};
    const GuideLine guide = guides_[index].guide;
    QStringList rows;
    rows.append(guide.orientation == GuideOrientation::Horizontal
                    ? tr("横向辅助线 val=%1（连线几何交点，非原始采样）").arg(guide.value, 0, 'g', 12)
                    : tr("纵向辅助线 key=%1（最近真实采样，不插值）").arg(guide.value, 0, 'g', 12));
    const double visibleMinX = rangeContext_.hasCurrentRange ? rangeContext_.currentMinX : rangeContext_.globalMinX;
    const double visibleMaxX = rangeContext_.hasCurrentRange ? rangeContext_.currentMaxX : rangeContext_.globalMaxX;
    int intersectionCount = 0;
    const auto appendCrossing = [&](const QString& name, double x, double y, double endX = std::numeric_limits<double>::quiet_NaN()) {
        ++intersectionCount;
        if (intersectionCount > maxEntries) return;
        const QString xText = std::isnan(endX)
                                  ? QString::number(x, 'g', 12)
                                  : tr("%1～%2").arg(QString::number(x, 'g', 12), QString::number(endX, 'g', 12));
        rows.append(tr("%1：key=%2  val=%3").arg(name, xText, QString::number(y, 'g', 12)));
    };
    for (int seriesIndex = 0; seriesIndex < displaySources_.size(); ++seriesIndex) {
        if (seriesIndex < series_.size() && !series_[seriesIndex]->isVisible()) continue;
        const auto* dataPtr = displaySources_[seriesIndex];
        if (!dataPtr) continue;
        const auto& data = *dataPtr;
        const auto transform = displayTransforms_.value(seriesIndex);
        const QString label = data.unit.isEmpty() ? data.name : tr("%1 (%2)").arg(data.name, data.unit);
        const auto& samples = data.samples;
        if (samples.isEmpty()) continue;
        if (guide.orientation == GuideOrientation::Vertical) {
            const double x = guide.value;
            if (x >= visibleMinX && x <= visibleMaxX
                && x >= samples.first().x() && x <= samples.last().x()) {
                if (const auto* sample = NearestSample(samples, x)) {
                    const double value = transform.Apply(sample->y());
                    if (std::isfinite(value)) appendCrossing(label, sample->x(), value);
                }
            }
        } else {
            const double y = guide.value;
            if (samples.size() == 1 && samples.first().x() >= visibleMinX && samples.first().x() <= visibleMaxX
                && transform.Apply(samples.first().y()) == y) {
                appendCrossing(label, samples.first().x(), y);
            }
            const auto firstVisible = std::lower_bound(samples.begin(), samples.end(), visibleMinX,
                                                       [](const QPointF& point, double key) {
                                                           return point.x() < key;
                                                       });
            const auto afterVisible = std::upper_bound(firstVisible, samples.end(), visibleMaxX,
                                                       [](double key, const QPointF& point) {
                                                           return key < point.x();
                                                       });
            const qsizetype start = std::max<qsizetype>(1, firstVisible - samples.begin());
            const qsizetype end = std::min<qsizetype>(samples.size() - 1, afterVisible - samples.begin());
            double lastX = std::numeric_limits<double>::quiet_NaN();
            for (qsizetype i = start; i <= end; ++i) {
                QPointF p0 = samples[i - 1];
                QPointF p1 = samples[i];
                p0.setY(transform.Apply(p0.y()));
                p1.setY(transform.Apply(p1.y()));
                if (!std::isfinite(p0.y()) || !std::isfinite(p1.y())) continue;
                if (p1.x() < visibleMinX || p0.x() > visibleMaxX) continue;
                if (y < std::min(p0.y(), p1.y()) || y > std::max(p0.y(), p1.y())) continue;
                const double dy = p1.y() - p0.y();
                if (dy == 0.0) {
                    const double from = std::max(visibleMinX, p0.x());
                    const double to = std::min(visibleMaxX, p1.x());
                    appendCrossing(label, from, y, to);
                    lastX = to;
                    continue;
                }
                const double x = p0.x() + (y - p0.y()) * (p1.x() - p0.x()) / dy;
                if (x < visibleMinX || x > visibleMaxX) continue;
                if (std::isfinite(lastX) && std::abs(x - lastX) <= 1e-9 * std::max(1.0, std::abs(x))) continue;
                appendCrossing(label, x, y);
                lastX = x;
            }
        }
    }
    if (intersectionCount == 0) rows.append(tr("当前可见范围内无交点"));
    if (intersectionCount > maxEntries) {
        rows.append(tr("另有 %1 个交点；右键辅助线可复制全部").arg(intersectionCount - maxEntries));
    }
    return rows.join('\n');
}

void SignalChartView::ShowGuideTooltip(int index, const QPoint& globalPos) {
    if (guideReadoutsHidden_) return;
    const auto* screen = QGuiApplication::screenAt(globalPos);
    if (!screen) screen = this->screen();
    const QRect bounds = screen->availableGeometry().adjusted(4, 4, -4, -4);
    const int maxRows = std::max(1, bounds.height() / guidePopup_->fontMetrics().lineSpacing() - 4);
    guidePopup_->setText(GuideTooltip(index, std::min(40, maxRows)));
    guidePopup_->adjustSize();
    QPoint position = globalPos + QPoint(16, 20);
    if (position.y() + guidePopup_->height() > bounds.bottom())
        position.setY(globalPos.y() - guidePopup_->height() - 12);
    position.setX(std::clamp(position.x(), bounds.left(),
                           std::max(bounds.left(), bounds.right() - guidePopup_->width())));
    position.setY(std::clamp(position.y(), bounds.top(),
                           std::max(bounds.top(), bounds.bottom() - guidePopup_->height())));
    guidePopup_->move(position);
    guidePopup_->show();
}

void SignalChartView::HideGuideTooltip() {
    if (guidePopup_) guidePopup_->hide();
}

void SignalChartView::SetDenseGrid(bool enabled) {
    denseGrid_ = enabled;
    ApplyPlotGridStyle(chart(), denseGrid_, theme_);
    SetXAxisVisible(xAxisVisible_);
}

void SignalChartView::contextMenuEvent(QContextMenuEvent* event) {
    HideGuideTooltip();
    QMenu menu(this);
    auto* exportSamples = menu.addAction(tr("导出子图原始采样 CSV…"), this, [this] {
        emit ExportSamplesRequested(seriesIndices_);
    });
    exportSamples->setEnabled(!seriesIndices_.isEmpty());
    auto* declutter = menu.addAction(tr("防拥"));
    declutter->setObjectName("hideGuideReadouts");
    declutter->setCheckable(true);
    declutter->setChecked(guideReadoutsHidden_);
    connect(declutter, &QAction::toggled, this, &SignalChartView::SetGuideReadoutsHidden);
    auto* dense = menu.addAction(tr("密集纵轴"));
    dense->setObjectName("densePlotGrid");
    dense->setCheckable(true); dense->setChecked(denseGrid_);
    connect(dense, &QAction::toggled, this, &SignalChartView::SetDenseGrid);
    menu.addAction(tr("清空所有画布"), this, &SignalChartView::ClearAllDisplaysRequested)
        ->setObjectName("clearAllDisplays");
    menu.addSeparator();
    const int guideIndex = GuideAt(mapFromGlobal(event->globalPos()));
    if (guideIndex >= 0) {
        menu.addAction(tr("设置辅助线位置…"), this, [this, guideIndex] {
            const auto guide = guides_[guideIndex].guide;
            InputGuidePosition(guide.orientation, guide.value, guideIndex);
        });
        menu.addAction(tr("删除辅助线"), this, [this, guideIndex]() {
            delete guides_[guideIndex].item;
            delete guides_[guideIndex].outline;
            delete guides_[guideIndex].readout;
            guides_.removeAt(guideIndex);
            ScheduleGuideReadouts();
            HideGuideTooltip();
            emit GuidesEdited();
        });
        menu.addAction(tr("复制本线全部交点"), this, [this, guideIndex]() {
            QApplication::clipboard()->setText(
                GuideTooltip(guideIndex, std::numeric_limits<int>::max()));
        });
        menu.addSeparator();
    }
    const QPointF value = MapToValue(mapFromGlobal(event->globalPos()));
    menu.addAction(tr("添加横向辅助线"), this, [this, value]() {
        AddGuide(GuideOrientation::Horizontal, value.y());
    });
    menu.addAction(tr("添加纵向辅助线"), this, [this, value]() {
        AddGuide(GuideOrientation::Vertical, value.x());
    });
    menu.addAction(tr("横向辅助线位置…"), this, [this, value] { InputGuidePosition(GuideOrientation::Horizontal, value.y()); });
    menu.addAction(tr("垂向辅助线位置…"), this, [this, value] { InputGuidePosition(GuideOrientation::Vertical, value.x()); });
    if (!guides_.isEmpty()) {
        menu.addAction(tr("清空辅助线"), this, [this]() { SetGuideLines({}); emit GuidesEdited(); });
    }
    menu.addSeparator();
    auto* resetAction = menu.addAction(tr("还原横轴"));
    menu.addAction(tr("放大 / 还原子图"), this, [this] { emit FocusRequested(); });
    menu.addAction(tr("纵向放大"), this, [this] { ZoomY(.8); });
    menu.addAction(tr("纵向缩小"), this, [this] { ZoomY(1.25); });
    menu.addAction(tr("还原纵轴自动范围"), this, &SignalChartView::ResetYZoom);
    auto* detach = menu.addAction(tr("打散数据块"));
    detach->setObjectName("detachCursorBlocks");
    detach->setCheckable(true);
    detach->setChecked(cursorBlocksDetached_);
    connect(detach, &QAction::toggled, this, [this](bool detached) {
        cursorBlocksDetached_ = detached;
        draggingInfo_ = nullptr;
        for (auto* label : valueLabels_) {
            if (detached && label->isVisible()) RememberInfoBlock(label);
            else infoPositions_.remove(label);
        }
        if (cursorActive_) UpdateCursor(lastCursorX_);
    });
    menu.addAction(tr("还原信息块位置"), this, [this] {
        infoPositions_.clear();
        draggingInfo_ = nullptr;
        cursorBlocksDetached_ = false;
        UpdateHeaderLayout();
        if (cursorActive_) UpdateCursor(lastCursorX_);
    });
    connect(resetAction, &QAction::triggered, this, &SignalChartView::ResetXRangeRequested);
    if (seriesIndices_.size() > 1) {
        menu.addAction(tr("打散组合画布"), this, [this]() {
            emit SplitRequested(seriesIndices_);
        });
    }
    QVector<int> transformable;
    for (int signalIndex : seriesIndices_) {
        if (signalIndex >= 0) transformable.append(signalIndex);
    }
    if (!transformable.isEmpty()) {
        auto* transformMenu = menu.addMenu(tr("信号属性"));
        for (int signalIndex : transformable) {
            QString label = tr("信号 %1").arg(signalIndex);
            const int position = seriesIndices_.indexOf(signalIndex);
            if (position >= 0 && position < displaySources_.size() && displaySources_[position]) {
                label = displaySources_[position]->name;
            }
            transformMenu->addAction(label, this, [this, signalIndex]() {
                emit TransformRequested(signalIndex);
            });
        }
    }
    if (!seriesIndices_.isEmpty()) {
        menu.addAction(tr("关闭子图"), this, [this]() {
            emit HideSignalsRequested(seriesIndices_);
        });
    }
    menu.exec(event->globalPos());
    event->accept();
}

void SignalChartView::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData() &&
        (event->mimeData()->hasFormat(SignalTreeWidget::SIGNAL_INDICES_MIME) ||
         event->mimeData()->hasFormat(CHART_REORDER_MIME))) {
        event->acceptProposedAction();
        return;
    }
    event->ignore();
}

void SignalChartView::dragMoveEvent(QDragMoveEvent* event) {
    if (event->mimeData() &&
        (event->mimeData()->hasFormat(SignalTreeWidget::SIGNAL_INDICES_MIME) ||
         event->mimeData()->hasFormat(CHART_REORDER_MIME))) {
        event->acceptProposedAction();
        return;
    }
    event->ignore();
}

void SignalChartView::dropEvent(QDropEvent* event) {
    if (!event->mimeData()) {
        event->ignore();
        return;
    }

    if (event->mimeData()->hasFormat(CHART_REORDER_MIME)) {
        QByteArray payload = event->mimeData()->data(CHART_REORDER_MIME);
        QDataStream stream(&payload, QIODevice::ReadOnly);
        int fromIndex = -1;
        stream >> fromIndex;
        bool reorder = false;
        if (!stream.atEnd()) stream >> reorder;
        if (fromIndex < 0 || fromIndex == viewIndex_) {
            event->ignore();
            return;
        }
        if (reorder || (event->modifiers() & Qt::ShiftModifier)) {
            emit ReorderRequested(fromIndex, viewIndex_);
        } else {
            emit ChartMergeRequested(fromIndex, viewIndex_);
        }
        event->acceptProposedAction();
        return;
    }

    if (event->mimeData()->hasFormat(SignalTreeWidget::SIGNAL_INDICES_MIME)) {
        QByteArray payload = event->mimeData()->data(SignalTreeWidget::SIGNAL_INDICES_MIME);
        QDataStream stream(&payload, QIODevice::ReadOnly);
        QVector<int> dropped;
        stream >> dropped;

        QVector<int> merged = seriesIndices_;
        for (int idx : dropped) {
            if (idx >= 0 && !merged.contains(idx)) merged.append(idx);
        }
        if (merged.size() >= 2) {
            emit MergeDropped(merged, viewIndex_);
            event->acceptProposedAction();
            return;
        }
    }

    event->ignore();
}

QPointF SignalChartView::MapToValue(const QPoint& viewPos) const {
    if (!chart() || series_.isEmpty()) return {};
    const QPointF scenePos = mapToScene(viewPos);
    const QPointF chartPos = chart()->mapFromScene(scenePos);
    return chart()->mapToValue(chartPos, series_.first());
}

bool SignalChartView::IsHeaderDragZone(const QPoint& viewPos) const {
    if (!chart()) return false;
    const QRectF plotArea = chart()->plotArea();
    if (plotArea.isEmpty()) return false;

    const QPointF chartPos = chart()->mapFromScene(mapToScene(viewPos));
    qreal headerHeight = 0.0;
    if (headerTitle_) {
        headerHeight = QFontMetricsF(headerTitle_->font()).height();
    }
    const qreal dragBand = std::max(6.0, headerHeight + 4.0);
    return chartPos.y() < plotArea.top() + dragBand;
}

void SignalChartView::UpdateZeroLine() {
    if (!zeroLine_ || !chart() || series_.isEmpty()) return;
    auto* axisY = qobject_cast<QValueAxis*>(chart()->axes(Qt::Vertical, series_.first()).value(0));
    auto* axisX = qobject_cast<QValueAxis*>(chart()->axes(Qt::Horizontal, series_.first()).value(0));
    if (!axisY || !axisX) return;

    const double yMin = axisY->min();
    const double yMax = axisY->max();
    if (0.0 < yMin || 0.0 > yMax) {
        zeroLine_->setVisible(false);
        return;
    }

    const double minX = axisX->min();
    const double maxX = axisX->max();
    const QPointF left = chart()->mapToPosition(QPointF(minX, 0.0), series_.first());
    const QPointF right = chart()->mapToPosition(QPointF(maxX, 0.0), series_.first());
    zeroLine_->setLine(QLineF(left, right));
    zeroLine_->setVisible(true);
}

QGraphicsItem* SignalChartView::InfoBlockAt(const QPoint& viewPos) const {
    const QPointF scenePos = mapToScene(viewPos);
    for (auto it = valueLabels_.crbegin(); it != valueLabels_.crend(); ++it)
        if ((*it)->isVisible() && (*it)->sceneBoundingRect().contains(scenePos))
            return cursorBlocksDetached_ ? *it : nullptr;
    if (extremaLabel_ && extremaLabel_->isVisible() && extremaLabel_->sceneBoundingRect().contains(scenePos))
        return extremaLabel_;
    if (legendPanel_ && legendPanel_->isVisible() && legendPanel_->sceneBoundingRect().contains(scenePos))
        return legendPanel_;
    return nullptr;
}

void SignalChartView::RememberInfoBlock(QGraphicsItem* block) {
    const QRectF area = chart()->plotArea().adjusted(4, 4, -4, -4);
    const QRectF bounds = block->mapRectToParent(block->boundingRect());
    infoPositions_[block] = QPointF(
        std::clamp((bounds.left() - area.left()) / std::max(1.0, area.width()), 0.0, 1.0),
        std::clamp((bounds.top() - area.top()) / std::max(1.0, area.height()), 0.0, 1.0));
}

void SignalChartView::PlaceInfoBlocks() {
    if (!chart()) return;
    const QRectF area = chart()->plotArea().adjusted(4, 4, -4, -4);
    for (auto it = infoPositions_.cbegin(); it != infoPositions_.cend(); ++it) {
        auto* block = it.key();
        const QRectF bounds = block->boundingRect();
        block->setPos(area.topLeft() + QPointF(std::clamp(it.value().x() * area.width(), 0.0, std::max(0.0, area.width() - bounds.width())),
                                               std::clamp(it.value().y() * area.height(), 0.0, std::max(0.0, area.height() - bounds.height())))
                      - bounds.topLeft());
    }
}

void SignalChartView::SetExtremaText(const QStringList& lines) {
    extremaLines_ = lines;
    if (!extremaLabel_) {
        extremaLabel_ = new CursorValueLabel(QColor(Qt::yellow), theme_, chart());
        QFont font = extremaLabel_->font();
        font.setPointSizeF(std::max(8.0, font.pointSizeF() - 2.0));
        extremaLabel_->setFont(font);
        extremaLabel_->setZValue(1000);
    }
    UpdateHeaderLayout();
}

void SignalChartView::UpdateHeaderLayout() {
    if (!chart() || !headerTitle_ || !headerDesc_) return;
    if (emptyMessage_) {
        const QRectF area = chart()->plotArea();
        const QRectF bounds = emptyMessage_->boundingRect();
        emptyMessage_->setPos(area.center().x() - bounds.width() / 2,
                             area.center().y() - bounds.height() / 2);
    }
    const QRectF plotArea = chart()->plotArea();
    if (plotArea.isEmpty()) return;
    const QRect canvas = mapFromScene(chart()->mapToScene(plotArea)).boundingRect()
        .intersected(viewport()->rect()).adjusted(4, 4, -4, -4);
    closeButton_->move(canvas.right() - closeButton_->width() + 1, canvas.top());
    closeButton_->raise();
    if (extremaLabel_) {
        QStringList lines;
        for (int i = 0; i < extremaLines_.size(); ++i) {
            if (i >= series_.size() || !series_[i]->isVisible()) continue;
            for (const auto& line : extremaLines_[i].split('\n'))
                lines.append((series_.size() > 1 ? QStringLiteral("#%1 ").arg(i + 1) : QString{}) + line);
        }
        const QString full = lines.join('\n');
        const QFontMetricsF metrics(extremaLabel_->font());
        const int limit = std::max(3, int(plotArea.height() * 0.3 / metrics.height()));
        if (lines.size() > limit) {
            lines = lines.mid(0, ((limit - 1) / 2) * 2);
            lines.append(tr("更多极值…（悬停查看全部）"));
        }
        for (auto& line : lines)
            line = metrics.elidedText(line, Qt::ElideRight, std::max(0, int(plotArea.width() - 16)));
        extremaLabel_->setText(lines.join('\n'));
        extremaLabel_->setToolTip(full);
        extremaLabel_->setVisible(!lines.isEmpty());
        extremaLabel_->setPos(plotArea.left() + 6,
                             plotArea.top() + QFontMetricsF(headerTitle_->font()).height() + 8);
    }

    const qreal padding = 4.0;
    const qreal gap = 10.0;
    const qreal y = plotArea.top() + 2.0;

    const QFontMetricsF titleMetrics(headerTitle_->font());
    const QFontMetricsF descMetrics(headerDesc_->font());

    QString titleText = headerTitleText_;
    QString descText = headerDescText_;
    if (auto* axis = dynamic_cast<CompactValueAxis*>(chart()->axes(Qt::Vertical).value(0))) {
        if (!axis->Annotation().isEmpty()) descText += QStringLiteral("  ") + axis->Annotation();
    }
    headerDesc_->setToolTip(descText);
    headerTitle_->setToolTip(tr("拖动 ⠿ 调整顺序，拖动标题合并信号\n%1").arg(titleText));
    const qreal contentLeft = plotArea.left() + padding;
    const qreal contentRight = plotArea.right() - padding - closeButton_->width() - 6;
    qreal titleRight = contentRight;

    if (descText.isEmpty()) {
        headerDesc_->setVisible(false);
    } else {
        const qreal descMaxWidth = std::max(0.0, plotArea.width() * 0.5);
        const QString elidedDesc = descMetrics.elidedText(
            descText, Qt::ElideLeft, static_cast<int>(descMaxWidth));
        const qreal descWidth = descMetrics.horizontalAdvance(elidedDesc);
        const qreal descX = std::max(contentLeft, contentRight - descWidth);
        headerDesc_->setText(elidedDesc);
        headerDesc_->setPos(descX, y);
        headerDesc_->setVisible(true);
        titleRight = std::max(contentLeft, descX - gap);
    }

    const qreal titleWidth = std::max(0.0, titleRight - contentLeft);
    const QString elidedTitle = titleMetrics.elidedText(
        QStringLiteral("⠿ ") + titleText, Qt::ElideRight, static_cast<int>(titleWidth));
    headerTitle_->setText(elidedTitle);
    headerTitle_->setPos(contentLeft, y);

    if (legendPanel_) {
        QFont legendFont = headerTitle_->font();
        if (legendFont.pointSizeF() > 0.0) {
            legendFont.setPointSizeF(std::max(8.0, legendFont.pointSizeF() - 2.0));
        } else if (legendFont.pixelSize() > 0) {
            legendFont.setPixelSize(std::max(10, legendFont.pixelSize() - 3));
        }
        const QFontMetricsF legendMetrics(legendFont);
        const qreal rowHeight = legendMetrics.height();
        constexpr qreal inset = 6.0;
        constexpr qreal rowGap = 3.0;
        constexpr qreal textLeft = 22.0;
        qreal maxLabelWidth = 0.0;
        QStringList fullNames;
        for (int i = 0; i < series_.size(); ++i) {
            maxLabelWidth = std::max(maxLabelWidth,
                                    legendMetrics.horizontalAdvance(QStringLiteral("#%1  %2").arg(i + 1).arg(series_[i]->name())));
            const auto* source = displaySources_.value(i);
            fullNames.append(source ? source->name : series_[i]->name());
        }
        const qreal headerHeight = std::max(titleMetrics.height(), descMetrics.height());
        const qreal legendY = plotArea.top() + headerHeight + 6.0;
        const qreal maxHeight = plotArea.bottom() - padding - legendY;
        const int capacity = std::max(0, static_cast<int>(
            (maxHeight - 2 * inset + rowGap) / (rowHeight + rowGap)));
        const int rows = std::min(capacity, static_cast<int>(series_.size()));
        const bool overflow = rows < series_.size();
        const int signalRows = overflow ? std::max(0, rows - 1) : rows;
        const QString overflowText = tr("另 %1 个信号（悬停查看）")
                                         .arg(series_.size() - signalRows);
        if (overflow) {
            maxLabelWidth = std::max(maxLabelWidth, legendMetrics.horizontalAdvance(overflowText));
        }
        const qreal maxWidth = std::max(0.0, std::min<qreal>(240.0, plotArea.width() * 0.3));
        const qreal legendWidth = std::min(maxWidth, std::ceil(maxLabelWidth) + textLeft + inset);
        const qreal legendHeight = 2 * inset + rows * rowHeight + std::max(0, rows - 1) * rowGap;
        legendPanel_->setVisible(rows > 0 && legendWidth > textLeft + inset);
        legendPanel_->setRect(0, 0, legendWidth, legendHeight);
        legendPanel_->setPos(plotArea.right() - padding - legendWidth, legendY);
        legendPanel_->setToolTip(fullNames.join(QLatin1Char('\n')));
        for (int i = 0; i < legendLabels_.size(); ++i) {
            auto* label = legendLabels_[i];
            auto* swatch = legendSwatches_[i];
            label->setVisible(i < rows);
            swatch->setVisible(i < signalRows);
            if (i >= rows) continue;
            label->setFont(legendFont);
            const QString name = i < signalRows ? QStringLiteral("#%1  %2").arg(i + 1).arg(series_[i]->name()) : overflowText;
            label->setText(legendMetrics.elidedText(name, Qt::ElideRight,
                std::max(0, static_cast<int>(legendWidth - textLeft - inset))));
            label->setPos(textLeft, inset + i * (rowHeight + rowGap));
            if (i < signalRows) {
                const qreal yCenter = label->pos().y() + rowHeight * 0.5;
                swatch->setPen(QPen(series_[i]->pen().color(), 2));
                swatch->setLine(inset, yCenter, textLeft - 5, yCenter);
            }
        }
    }
    if (extremaLabel_ && extremaLabel_->isVisible() && !infoPositions_.contains(extremaLabel_) && legendPanel_ && legendPanel_->isVisible() && !infoPositions_.contains(legendPanel_)) {
        const QFontMetricsF metrics(extremaLabel_->font());
        QStringList lines = extremaLabel_->text().split('\n');
        const int width = std::max(0, int(legendPanel_->pos().x() - extremaLabel_->pos().x() - 10));
        for (auto& line : lines) line = metrics.elidedText(line, Qt::ElideRight, width);
        extremaLabel_->setText(lines.join('\n'));
    }
    PlaceInfoBlocks();
}

void SignalChartView::StartReorderDrag() {
    if (viewIndex_ < 0) return;
    auto* drag = new QDrag(this);
    auto* mime = new QMimeData();
    QByteArray payload;
    QDataStream stream(&payload, QIODevice::WriteOnly);
    stream << viewIndex_ << reorderGrip_;
    mime->setData(CHART_REORDER_MIME, payload);
    drag->setMimeData(mime);
    drag->exec(Qt::MoveAction);
}

void SignalChartView::UpdateCursor(double cursorX) {
    for (auto* point : cursorSamples_) point->hide();
    lastCursorX_ = cursorX;
    if (!chart() || series_.isEmpty()) return;

    auto* axisY = qobject_cast<QValueAxis*>(chart()->axes(Qt::Vertical, series_.first()).value(0));
    if (!axisY) return;

    const double yMin = axisY->min();
    const double yMax = axisY->max();
    const QPointF top = chart()->mapToPosition(QPointF(cursorX, yMax), series_.first());
    const QPointF bottom = chart()->mapToPosition(QPointF(cursorX, yMin), series_.first());
    if (crosshair_) {
        crosshair_->setLine(QLineF(top, bottom));
        crosshair_->setVisible(true);
    }

    for (auto* label : valueLabels_) {
        if (label) label->setVisible(false);
    }

    struct CursorLabelPlacement {
        QGraphicsSimpleTextItem* label = nullptr;
        qreal desiredTop = 0.0;
        qreal top = 0.0;
        qreal width = 0.0;
        qreal height = 0.0;
    };
    QVector<CursorLabelPlacement> placements;
    placements.reserve(valueLabels_.size());

    for (int i = 0; i < valueLabels_.size() && i < displaySources_.size(); ++i) {
        if (!displaySources_[i]) continue;
        const auto& seriesData = *displaySources_[i];
        if (seriesData.samples.isEmpty()) continue;

        const auto* sample = NearestSample(seriesData.samples, cursorX);
        if (!sample) continue;
        const double value = displayTransforms_.value(i).Apply(sample->y());
        if (!std::isfinite(value)) continue;
        auto* label = valueLabels_[i];
        if (!label) continue;
        const QString keyText = QString::number(sample->x(), 'g', 12);
        const QString valueText = QString::number(value, 'f', 4);
        label->setText(series_.size() > 1
                           ? QStringLiteral("k:%1  v:%2  #%3").arg(keyText, valueText).arg(i + 1)
                           : QStringLiteral("k:%1\nv:%2").arg(keyText, valueText));
        label->setToolTip(tr("最近数据点（不插值；派生图为所选运算结果）\n游标时间: %1\n数据时间: %2\n值: %3")
            .arg(cursorX, 0, 'g', 17).arg(sample->x(), 0, 'g', 17).arg(value, 0, 'g', 17));
        auto* seriesRef = series_.value(i);
        if (!seriesRef) seriesRef = series_.first();
        const QPointF valuePoint = chart()->mapToPosition(QPointF(cursorX, value), seriesRef);
        const QRectF bounds = label->boundingRect();
        if (auto* point = cursorSamples_.value(i)) {
            point->setPos(chart()->mapToPosition(QPointF(sample->x(), value), seriesRef));
            point->setVisible(chart()->plotArea().contains(point->pos()));
        }
        const qreal desiredTop = series_.size() > 1 ? valuePoint.y() - bounds.height() / 2
                                                    : chart()->plotArea().top() + 22.0;
        placements.append({label, desiredTop, 0.0,
                           bounds.width(), bounds.height()});
    }

    if (placements.isEmpty()) { LayoutGuideReadouts(); return; }
    std::stable_sort(placements.begin(), placements.end(),
                     [](const auto& left, const auto& right) {
        return left.desiredTop < right.desiredTop;
    });

    QRectF labelArea = chart()->plotArea().adjusted(2.0, 2.0, -2.0, -2.0);
    if (extremaLabel_ && extremaLabel_->isVisible()) {
        const QRectF extrema = extremaLabel_->mapRectToParent(extremaLabel_->boundingRect());
        if (top.x() >= extrema.left() - 6 && top.x() <= extrema.right() + 6)
            labelArea.setTop(std::max(labelArea.top(), extrema.bottom() + 4));
    }
    if (labelArea.width() <= 0.0 || labelArea.height() <= 0.0) return;
    const qreal gap = 3.0;
    qreal maxHeight = 0.0;
    for (const auto& placement : placements) {
        maxHeight = std::max(maxHeight, placement.height);
    }
    const int laneCapacity = std::max(
        1, static_cast<int>((labelArea.height() + gap) / std::max(1.0, maxHeight + gap)));
    const int laneCount = (placements.size() + laneCapacity - 1) / laneCapacity;

    struct LaneLayout {
        int begin = 0;
        int end = 0;
        qreal width = 0.0;
        bool placeRight = true;
        qreal x = 0.0;
    };
    QVector<LaneLayout> lanes;
    lanes.reserve(laneCount);
    for (int laneIndex = 0; laneIndex < laneCount; ++laneIndex) {
        LaneLayout lane;
        lane.begin = laneIndex * laneCapacity;
        lane.end = std::min(lane.begin + laneCapacity,
                            static_cast<int>(placements.size()));
        for (int i = lane.begin; i < lane.end; ++i) {
            lane.width = std::max(lane.width, placements[i].width);
        }

        qreal nextTop = labelArea.top();
        for (int i = lane.begin; i < lane.end; ++i) {
            auto& placement = placements[i];
            const qreal latestTop = std::max(
                labelArea.top(), labelArea.bottom() - placement.height);
            placement.top = std::clamp(placement.desiredTop, labelArea.top(), latestTop);
            placement.top = std::max(placement.top, nextTop);
            nextTop = placement.top + placement.height + gap;
        }
        for (int i = lane.end - 1; i >= lane.begin; --i) {
            auto& placement = placements[i];
            const qreal latestTop = i == lane.end - 1
                ? labelArea.bottom() - placement.height
                : placements[i + 1].top - gap - placement.height;
            placement.top = std::min(placement.top, latestTop);
        }
        if (placements[lane.begin].top < labelArea.top()) {
            placements[lane.begin].top = labelArea.top();
            for (int i = lane.begin + 1; i < lane.end; ++i) {
                placements[i].top = std::max(
                    placements[i].top,
                    placements[i - 1].top + placements[i - 1].height + gap);
            }
        }
        // Center each touching stack around its samples while preserving clearance.
        qreal floor = labelArea.top();
        for (int first = lane.begin; first < lane.end;) {
            int end = first + 1;
            qreal excess = placements[first].top - placements[first].desiredTop;
            while (end < lane.end && placements[end].top <=
                   placements[end - 1].top + placements[end - 1].height + gap + 0.01) {
                excess += placements[end].top - placements[end].desiredTop;
                ++end;
            }
            const qreal shift = std::clamp(excess / (end - first), 0.0,
                                           std::max(0.0, placements[first].top - floor));
            for (int i = first; i < end; ++i) placements[i].top -= shift;
            floor = placements[end - 1].top + placements[end - 1].height + gap;
            first = end;
        }
        lanes.append(lane);
    }

    const qreal cursorPixelX = top.x();
    qreal rightBoundary = labelArea.right();
    if (legendPanel_ && legendPanel_->isVisible() && !infoPositions_.contains(legendPanel_)) {
        rightBoundary = std::min(rightBoundary, legendPanel_->pos().x() - gap);
    }
    qreal rightX = cursorPixelX + 6.0;
    qreal leftX = cursorPixelX - 6.0;
    for (auto& lane : lanes) {
        const qreal rightSpace = rightBoundary - rightX;
        const qreal leftSpace = leftX - labelArea.left();
        lane.placeRight = rightSpace >= lane.width
            && (leftSpace < lane.width || rightSpace >= leftSpace);
        if (lane.placeRight) {
            lane.x = std::clamp(rightX, labelArea.left(),
                                std::max(labelArea.left(), rightBoundary - lane.width));
            rightX = lane.x + lane.width + gap;
        } else {
            lane.x = std::clamp(leftX - lane.width, labelArea.left(),
                                std::max(labelArea.left(), labelArea.right() - lane.width));
            leftX = lane.x - gap;
        }
    }

    for (const auto& lane : lanes) {
        // Keep the existing lane packing as a fallback for dense views.
        // Only probe the displayed paths within this lane's horizontal span.
        QVector<QPair<qreal, qreal>> occupiedY;
        qsizetype probeBudget = 4096;
        constexpr qreal curveClearance = 5.0;
        if (series_.size() > 1 && !cursorBlocksDetached_) {
            for (const auto& paths : segmentSeries_) {
                for (auto* path : paths) {
                    if (--probeBudget < 0) break;
                    if (!path->isVisible()) continue;
                    const auto left = chart()->mapToValue({lane.x - curveClearance, top.y()}, path);
                    const auto right = chart()->mapToValue({lane.x + lane.width + curveClearance, top.y()}, path);
                    const auto range = PathYRange(path->points(), std::min(left.x(), right.x()),
                                                  std::max(left.x(), right.x()), probeBudget);
                    if (!range) continue;
                    const qreal a = chart()->mapToPosition({left.x(), range->first}, path).y();
                    const qreal b = chart()->mapToPosition({left.x(), range->second}, path).y();
                    occupiedY.append({std::min(a, b) - curveClearance, std::max(a, b) + curveClearance});
                }
                if (probeBudget < 0) break;
            }
        }
        for (int i = lane.begin; i < lane.end; ++i) {
            auto& placement = placements[i];
            if (probeBudget >= 0 && !occupiedY.isEmpty()) {
                const qreal firstTop = i == lane.begin ? labelArea.top()
                    : placements[i - 1].top + placements[i - 1].height + gap;
                const qreal lastTop = (i + 1 == lane.end ? labelArea.bottom()
                    : placements[i + 1].top - gap) - placement.height;
                const auto clearsCurves = [&](qreal candidate) {
                    return std::none_of(occupiedY.cbegin(), occupiedY.cend(), [&](const auto& band) {
                        return candidate < band.second && candidate + placement.height > band.first;
                    });
                };
                if (!clearsCurves(placement.top) && firstTop <= lastTop) {
                    // Try small offsets first so the readout still tracks its own sample.
                    for (qreal distance = 4.0; distance <= 48.0; distance += 4.0) {
                        const qreal above = std::clamp(placement.top - distance, firstTop, lastTop);
                        const qreal below = std::clamp(placement.top + distance, firstTop, lastTop);
                        const bool aboveClear = clearsCurves(above);
                        const bool belowClear = clearsCurves(below);
                        if (!aboveClear && !belowClear) continue;
                        placement.top = aboveClear && (!belowClear
                            || std::abs(above - placement.desiredTop) <= std::abs(below - placement.desiredTop))
                            ? above : below;
                        break;
                    }
                }
            }
            const qreal x = lane.placeRight ? lane.x
                                            : lane.x + lane.width - placement.width;
            placement.label->setPos(QPointF(x, placement.top)
                                    - placement.label->boundingRect().topLeft());
            placement.label->setVisible(true);
            if (cursorBlocksDetached_ && !infoPositions_.contains(placement.label)) RememberInfoBlock(placement.label);
        }
    }
    PlaceInfoBlocks();
    LayoutGuideReadouts();
}
