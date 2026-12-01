#include "ui/TrajectoryView.h"
#include "ui/CompactValueAxis.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QGraphicsLineItem>
#include <QGraphicsEllipseItem>
#include "ui/PlotGridStyle.h"
#include <QMenu>
#include <QCompleter>
#include <QDataStream>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSplitter>
#include <QSortFilterProxyModel>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QStyle>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <QtCharts/QChart>
#include <QtCharts/QChartView>
#include <QtCharts/QLegend>
#include <QtCharts/QLegendMarker>
#include <QtCharts/QLineSeries>
#include <QtCharts/QScatterSeries>
#include <QtCharts/QValueAxis>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <tuple>

namespace {

constexpr const char* kTrajectoryPlotMime = "application/x-pat-trajectory-plot";
constexpr int kMaxDrawPointsPerTrack = 4000;

int CoordinateScore(const QString& name, bool longitude, bool latitude, bool altitude) {
    const QString normalized = name.trimmed().toLower();
    QStringList terms;
    if (longitude) terms = {QStringLiteral("经度"), QStringLiteral("longitude"), QStringLiteral("lon")};
    if (latitude) terms = {QStringLiteral("纬度"), QStringLiteral("latitude"), QStringLiteral("lat")};
    if (altitude) terms = {QStringLiteral("高度"), QStringLiteral("海拔"), QStringLiteral("altitude"),
                           QStringLiteral("height"), QStringLiteral("alt")};
    int score = -1;
    for (const auto& term : terms) {
        if (normalized == term) score = std::max(score, 70);
        else if (normalized.contains(term)) score = std::max(score, 50);
    }
    if (score >= 0 && normalized.contains(QStringLiteral("组合"))) score += 40;
    else if (score >= 0 && normalized.contains(QStringLiteral("gnss"))) score += 20;
    return score;
}

int SelectedSignal(const QComboBox* combo) {
    if (!combo || combo->currentIndex() < 0) return -1;
    bool ok = false;
    const int signal = combo->currentData().toInt(&ok);
    return ok ? signal : -1;
}

bool SignalInGroup(const pat::SignalFormat& signal, const QString& groupPath) {
    if (groupPath.isEmpty()) return true;
    const QString signalGroup = signal.groupPath.trimmed();
    return signalGroup == groupPath || signalGroup.startsWith(groupPath + QLatin1Char('/'));
}

constexpr int FieldNameRole = Qt::UserRole + 1;

// Sort only the completion popup. The combo retains its source rows and signal IDs.
class FieldCompletionOrder final : public QSortFilterProxyModel {
public:
    using QSortFilterProxyModel::QSortFilterProxyModel;

    void SetQuery(const QString& text) {
        query_ = text.trimmed();
        invalidate();
    }
private:
    bool lessThan(const QModelIndex& left, const QModelIndex& right) const override {
        const auto exact = [&](const QModelIndex& index) {
            return index.data(FieldNameRole).toString().compare(query_, Qt::CaseInsensitive) == 0;
        };
        const bool a = exact(left), b = exact(right);
        return a != b ? a : left.row() < right.row();
    }
    QString query_;
};

void ConfigureSearchableCombo(QComboBox* combo, const QString& placeholder, bool rankFields = true) {
    if (!combo) return;
    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    combo->setMaxVisibleItems(24);
    combo->setMinimumContentsLength(14);
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->lineEdit()->setPlaceholderText(placeholder);
    if (auto* completer = combo->completer()) {
        if (rankFields) {
            auto* order = new FieldCompletionOrder(completer);
            order->setSourceModel(combo->model());
            order->sort(0);
            completer->setModel(order);
            QObject::connect(combo->lineEdit(), &QLineEdit::textEdited, order, &FieldCompletionOrder::SetQuery);
        }
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        completer->setCompletionMode(QCompleter::PopupCompletion);
        completer->setFilterMode(Qt::MatchContains);
        completer->setMaxVisibleItems(24);
    }
}

std::pair<double, double> PaddedRange(double minimum, double maximum) {
    const double span = maximum - minimum;
    const double center = minimum + span / 2.0;
    const double padding = span > 0.0 && std::isfinite(span)
        ? span * 0.05 : std::max(1e-6, std::abs(center) * 1e-7);
    const double low = minimum - padding;
    const double high = maximum + padding;
    if (!std::isfinite(low) || !std::isfinite(high) || high <= low) {
        return {-1.0, 1.0};
    }
    return {low, high};
}

}  // namespace

class Trajectory3DCanvas final : public QWidget {
public:
    struct Track {
        QString name;
        QColor color;
        QVector<pat::TrajectoryPoint3D> points;
    };

    explicit Trajectory3DCanvas(QWidget* parent = nullptr) : QWidget(parent) {
        setMinimumHeight(230);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        readout_ = new QLabel(this);
        readout_->setObjectName("trajectory3DMousePosition");
        readout_->setAttribute(Qt::WA_TransparentForMouseEvents);
        readout_->setStyleSheet(BuildReadoutStyleSheet(theme_));
        readout_->hide();
    }

    void SetTheme(const AppTheme& theme) {
        theme_ = theme;
        readout_->setStyleSheet(BuildReadoutStyleSheet(theme_));
        update();
    }

    void SetTracks(QVector<Track> tracks) {
        tracks_ = std::move(tracks);
        update();
    }
    void SetDenseGrid(bool enabled) { denseGrid_ = enabled; update(); }
    void SetCursorPoints(QVector<pat::TrajectoryPoint3D> points) {
        cursorPoints_ = std::move(points);
        setProperty("timeCursorPointCount", cursorPoints_.size());
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        picks_.clear();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.fillRect(rect(), theme_.plotBackgroundEven);
        const QRectF area = rect().adjusted(48, 20, -24, -34);

        bool hasPoints = false;
        double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0, minZ = 0.0, maxZ = 0.0;
        for (const auto& track : tracks_) {
            for (const auto& point : track.points) {
                if (!hasPoints) {
                    minX = maxX = point.x;
                    minY = maxY = point.y;
                    minZ = maxZ = point.z;
                    hasPoints = true;
                } else {
                    minX = std::min(minX, point.x); maxX = std::max(maxX, point.x);
                    minY = std::min(minY, point.y); maxY = std::max(maxY, point.y);
                    minZ = std::min(minZ, point.z); maxZ = std::max(maxZ, point.z);
                }
            }
        }
        if (!hasPoints) {
            UpdateReadout();
            painter.setPen(theme_.axisText);
            painter.drawText(area, Qt::AlignCenter, tr("等待三列有效数据"));
            return;
        }

        const double spanX = std::max(1e-12, maxX - minX);
        const double spanY = std::max(1e-12, maxY - minY);
        const double spanZ = std::max(1e-12, maxZ - minZ);
        const double yaw = yawDegrees_ * std::numbers::pi / 180.0;
        const double pitch = pitchDegrees_ * std::numbers::pi / 180.0;
        const double cy = std::cos(yaw), sy = std::sin(yaw);
        const double cp = std::cos(pitch), sp = std::sin(pitch);
        const double baseScale = std::min(area.width(), area.height()) * 0.34 * zoom_;
        const QPointF center = area.center() + panOffset_;
        const auto projectNormalized = [&](double nx, double ny, double nz) {
            const double rx = nx * cy - nz * sy;
            const double rz = nx * sy + nz * cy;
            const double ry = ny * cp - rz * sp;
            const double depth = ny * sp + rz * cp;
            const double perspective = 1.0 / std::max(1.5, 3.4 + depth * 0.45);
            return QPointF(center.x() + rx * baseScale * perspective * 3.0,
                           center.y() - ry * baseScale * perspective * 3.0);
        };
        const auto projectPoint = [&](const pat::TrajectoryPoint3D& point) {
            return projectNormalized((point.x - minX) / spanX * 2.0 - 1.0,
                                     (point.y - minY) / spanY * 2.0 - 1.0,
                                     (point.z - minZ) / spanZ * 2.0 - 1.0);
        };

        static constexpr std::array<std::array<int, 2>, 12> edges = {{{0,1},{0,2},{0,4},
            {1,3},{1,5},{2,3},{2,6},{3,7},{4,5},{4,6},{5,7},{6,7}}};
        std::array<QPointF, 8> cube;
        for (int i = 0; i < 8; ++i) {
            cube[static_cast<size_t>(i)] = projectNormalized(
                (i & 1) ? 1.0 : -1.0, (i & 2) ? 1.0 : -1.0, (i & 4) ? 1.0 : -1.0);
        }
        painter.setPen(QPen(theme_.gridLine, 1.0, Qt::DashLine));
        for (const auto& edge : edges) painter.drawLine(cube[edge[0]], cube[edge[1]]);
        if (denseGrid_) {
            painter.setPen(QPen(theme_.gridLine, 0.7, Qt::DotLine));
            for (int i = 1; i < 10; ++i) {
                const double v = -1.0 + i * 0.2;
                painter.drawLine(projectNormalized(v, -1, -1), projectNormalized(v, -1, 1));
                painter.drawLine(projectNormalized(-1, -1, v), projectNormalized(1, -1, v));
                painter.drawLine(projectNormalized(-1, v, -1), projectNormalized(1, v, -1));
                painter.drawLine(projectNormalized(v, -1, -1), projectNormalized(v, 1, -1));
            }
        }

        for (const auto& track : tracks_) {
            if (track.points.isEmpty()) continue;
            for (const auto& point : track.points) picks_.append({projectPoint(point), point, track.name});
            QPainterPath path;
            path.moveTo(projectPoint(track.points.first()));
            for (qsizetype i = 1; i < track.points.size(); ++i) path.lineTo(projectPoint(track.points[i]));
            painter.setPen(QPen(track.color, theme_.seriesLineWidth));
            painter.drawPath(path);
            painter.setBrush(track.color);
            painter.setPen(QPen(theme_.guideOutline, 1.0));
            painter.drawEllipse(projectPoint(track.points.last()), 4.5, 4.5);
        }

        for (const auto& point : cursorPoints_) {
            const QPointF position = projectPoint(point);
            painter.setBrush(Qt::yellow);
            painter.setPen(QPen(QColor("#171c22"), 3));
            painter.drawEllipse(position, 7, 7);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(Qt::yellow, 2));
            painter.drawEllipse(position, 11, 11);
        }
        painter.setPen(theme_.axisText);
        painter.drawText(QRectF(area.left(), area.bottom() + 8, area.width(), 22),
                         Qt::AlignCenter, tr("左键旋转 · 中键平移 · 滚轮缩放 · 双击复位"));
        qreal legendX = area.left() + 8;
        const qreal legendY = area.top() + 8;
        for (const auto& track : tracks_) {
            painter.setPen(QPen(track.color, 3.0));
            painter.drawLine(QPointF(legendX, legendY + 6), QPointF(legendX + 18, legendY + 6));
            painter.setPen(theme_.axisText);
            painter.drawText(QPointF(legendX + 23, legendY + 11), track.name);
            legendX += 30 + painter.fontMetrics().horizontalAdvance(track.name);
            if (legendX > area.right() - 100) break;
        }
        UpdateReadout();
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::MiddleButton) {
            panning_ = true; lastMouse_ = event->position().toPoint();
            setCursor(Qt::ClosedHandCursor); event->accept(); return;
        }
        if (event->button() == Qt::LeftButton) {
            rotating_ = true;
            lastMouse_ = event->position().toPoint();
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (panning_) {
            if (event->buttons() & Qt::MiddleButton) {
                panOffset_ += event->position().toPoint() - lastMouse_;
                lastMouse_ = event->position().toPoint();
                update(); event->accept(); return;
            }
            panning_ = false; unsetCursor();
        }
        pointer_ = event->position();
        pointerInside_ = rect().contains(pointer_.toPoint());
        UpdateReadout();
        if (rotating_ && (event->buttons() & Qt::LeftButton)) {
            const QPoint delta = event->position().toPoint() - lastMouse_;
            lastMouse_ = event->position().toPoint();
            yawDegrees_ += delta.x() * 0.6;
            pitchDegrees_ = std::clamp(pitchDegrees_ + delta.y() * 0.6, -89.0, 89.0);
            update();
            event->accept();
            return;
        }
        QWidget::mouseMoveEvent(event);
    }

    void leaveEvent(QEvent* event) override {
        pointerInside_ = false;
        readout_->hide();
        QWidget::leaveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::MiddleButton) { panning_ = false; unsetCursor(); }
        if (event->button() == Qt::LeftButton) rotating_ = false;
        QWidget::mouseReleaseEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override {
        yawDegrees_ = -35.0;
        pitchDegrees_ = 24.0;
        zoom_ = 1.0;
        panOffset_ = {};
        update();
        event->accept();
    }

    void wheelEvent(QWheelEvent* event) override {
        zoom_ = std::clamp(zoom_ * (event->angleDelta().y() > 0 ? 1.12 : 0.89), 0.35, 4.0);
        update();
        event->accept();
    }

private:
    struct Pick { QPointF screen; pat::TrajectoryPoint3D point; QString name; };
    QVector<Pick> picks_;
    QLabel* readout_ = nullptr;
    QPointF pointer_;
    bool pointerInside_ = false;
    void UpdateReadout() {
        if (!pointerInside_) { readout_->hide(); return; }
        const Pick* nearest = nullptr;
        double distance = 12.0;
        for (const auto& pick : picks_) {
            const double d = QLineF(pointer_, pick.screen).length();
            if (d <= distance) { nearest = &pick; distance = d; }
        }
        QString text = tr("屏幕(px): %1, %2").arg(pointer_.x(), 0, 'f', 0).arg(pointer_.y(), 0, 'f', 0);
        if (nearest) text += tr("\n最近轨迹点 %1  X: %2  Y: %3  Z: %4").arg(nearest->name,
            QString::number(nearest->point.x, 'g', 10), QString::number(nearest->point.y, 'g', 10), QString::number(nearest->point.z, 'g', 10));
        else text += tr("  · 未命中轨迹点");
        readout_->setText(text);
        readout_->setToolTip(text);
        readout_->setMaximumWidth(std::max(1, width() - 12));
        readout_->setWordWrap(true);
        readout_->adjustSize();
        readout_->move(6, std::max(0, height() - readout_->height() - 4));
        readout_->show(); readout_->raise();
    }
    QVector<Track> tracks_;
    QVector<pat::TrajectoryPoint3D> cursorPoints_;
    AppTheme theme_ = ThemeFor(AppThemeId::IndoorDark);
    bool rotating_ = false;
    bool panning_ = false;
    bool denseGrid_ = false;
    QPointF panOffset_;
    QPoint lastMouse_;
    double yawDegrees_ = -35.0;
    double pitchDegrees_ = 24.0;
    double zoom_ = 1.0;
};

TrajectoryPlotWidget::TrajectoryPlotWidget(int plotId, TrajectoryDimension dimension, QWidget* parent)
    : QFrame(parent), plotId_(plotId), dimension_(dimension) {
    setObjectName(QStringLiteral("trajectoryPlot_%1").arg(plotId_));
    setFrameShape(QFrame::StyledPanel);
    setMinimumHeight(300);
    setAcceptDrops(true);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(3, 0, 3, 0);
    layout->setSpacing(1);

    auto* header = new QHBoxLayout;
    header->setSpacing(12);
    headerTitle_ = new QLabel(tr("⠿  空间子图 %1").arg(plotId_ + 1), this);
    headerTitle_->setObjectName(QStringLiteral("trajectoryDragHandle_%1").arg(plotId_));
    headerTitle_->setCursor(Qt::OpenHandCursor);
    headerTitle_->installEventFilter(this);
    headerTitle_->setToolTip(tr("拖动 ⠿ 调整顺序，拖动标题合并子图"));
    QFont headerFont = headerTitle_->font();
    headerFont.setBold(true);
    headerTitle_->setFont(headerFont);
    dimensionLabel_ = new QLabel(dimension_ == TrajectoryDimension::TwoD ? tr("二维") : tr("三维"), this);
    autoRange_ = new QCheckBox(tr("自动范围"), this);
    autoRange_->setProperty("plotOption", true);
    autoRange_->setChecked(true);
    autoRange_->setVisible(dimension_ == TrajectoryDimension::TwoD);
    auto* removeButton = new QToolButton(this);
    removeButton->setObjectName(QStringLiteral("removeTrajectoryPlot_%1").arg(plotId_));
    removeButton->setIcon(style()->standardIcon(QStyle::SP_TitleBarCloseButton));
    removeButton->setAccessibleName(tr("删除子图"));
    removeButton->setAutoRaise(true);
    removeButton->setToolTip(tr("关闭子图"));
    connect(removeButton, &QToolButton::clicked, this, [this]() { emit RemoveRequested(plotId_); });
    header->addWidget(headerTitle_);
    header->addWidget(dimensionLabel_);
    header->addStretch();
    header->addWidget(autoRange_);
    equalAspect_ = new QCheckBox(tr("等比例坐标"), this);
    equalAspect_->setProperty("plotOption", true);
    equalAspect_->setObjectName(QStringLiteral("trajectoryEqualAspect"));
    equalAspect_->setVisible(dimension_ == TrajectoryDimension::TwoD);
    equalAspect_->setToolTip(tr("X/Y 每单位对应相同像素长度（类似 axis equal）；不改变数据。请确保两轴单位可直接比较，经纬度不等于实际地面距离。"));
    header->addWidget(equalAspect_);
    if (dimension_ == TrajectoryDimension::TwoD) {
        coordinateMode_ = new QComboBox(this);
        coordinateMode_->setObjectName("trajectoryCoordinateMode");
        coordinateMode_->addItems({tr("平面坐标"), tr("经纬度 · 度"), tr("经纬度 · 弧度")});
        coordinateMode_->setToolTip(tr("地理模式：X 为经度，Y 为纬度；平面模式：两轴须为相同单位"));
        header->addWidget(coordinateMode_);
        measureEnabled_ = new QCheckBox(tr("测距"), this);
        measureEnabled_->setProperty("plotOption", true);
        measureEnabled_->setObjectName("trajectoryMeasure");
        measureEnabled_->setToolTip(tr("单击采样点设置起终点，右键清除锚点"));
        header->addWidget(measureEnabled_);
        connect(coordinateMode_, &QComboBox::currentIndexChanged, this, [this](int mode) {
            ClearMeasurement();
            dimensionLabel_->setText(mode ? tr("地理") : tr("二维"));
        });
        connect(measureEnabled_, &QCheckBox::toggled, this, [this](bool enabled) {
            ClearMeasurement();
            if (pointerReadout_) pointerReadout_->hide();
            chartView_->setRubberBand(enabled ? QChartView::NoRubberBand : QChartView::RectangleRubberBand);
            chartView_->viewport()->setCursor(enabled ? Qt::CrossCursor : Qt::ArrowCursor);
        });
    }
    auto* showTracks = new QCheckBox(tr("显示全部轨迹"), this);
    showTracks->setProperty("plotOption", true);
    showTracks->setObjectName(QStringLiteral("trajectoryShowAll"));
    showTracks->setChecked(true);
    showTracks->setTristate(true);
    header->addWidget(showTracks);
    connect(showTracks, &QCheckBox::clicked, this, [this](bool visible) {
        for (auto& track : tracks_) {
            const QSignalBlocker blocker(track.visible);
            track.visible->setChecked(visible);
        }
        Render();
    });
    header->addWidget(removeButton);
    layout->addLayout(header);

    trackRows_ = new QWidget(this);
    auto* trackLayout = new QVBoxLayout(trackRows_);
    trackLayout->setContentsMargins(0, 0, 0, 0);
    trackLayout->setSpacing(3);
    layout->addWidget(trackRows_);

    if (dimension_ == TrajectoryDimension::TwoD) {
        auto* chart = new QChart;
        chart->setPlotAreaBackgroundVisible(true);
        chart->setMargins(QMargins(4, 0, 28, 0));
        xAxis_ = new CompactValueAxis(chart);
        yAxis_ = new CompactValueAxis(chart);
        static_cast<CompactValueAxis*>(xAxis_)->SetStableLabelWidth();
        static_cast<CompactValueAxis*>(yAxis_)->SetStableLabelWidth();
        xAxis_->setRange(-1.0, 1.0);
        yAxis_->setRange(-1.0, 1.0);
        xAxis_->setTickCount(5);
        yAxis_->setTickCount(5);
        chart->addAxis(xAxis_, Qt::AlignBottom);
        chart->addAxis(yAxis_, Qt::AlignLeft);
        chartView_ = new QChartView(chart, this);
        chartView_->setFrameShape(QFrame::NoFrame);
        chartView_->setObjectName(plotId_ == 0 ? QStringLiteral("trajectoryChart")
                                               : QStringLiteral("trajectoryChart_%1").arg(plotId_));
        chartView_->setRenderHint(QPainter::Antialiasing, true);
        chartView_->setViewportUpdateMode(QGraphicsView::FullViewportUpdate);
        chart->setCacheMode(QGraphicsItem::NoCache);
        chartView_->setRubberBand(QChartView::RectangleRubberBand);
        chartView_->setAcceptDrops(true);
        chartView_->viewport()->setAcceptDrops(true);
        chartView_->viewport()->installEventFilter(this);
        chartView_->setMouseTracking(true);
        chartView_->viewport()->setMouseTracking(true);
        pointerReadout_ = new QLabel(chartView_->viewport());
        pointerReadout_->setObjectName("trajectory2DMousePosition");
        pointerReadout_->setAttribute(Qt::WA_TransparentForMouseEvents);
        pointerReadout_->setStyleSheet(BuildReadoutStyleSheet(theme_));
        pointerReadout_->hide();
        measureReadout_ = new QLabel(chartView_->viewport());
        measureReadout_->setObjectName("trajectoryMeasureReadout");
        measureReadout_->setAttribute(Qt::WA_TransparentForMouseEvents);
        measureReadout_->hide();
        measureLine_ = new QGraphicsLineItem(chart);
        measureAnchorMark_ = new QGraphicsEllipseItem(chart);
        measureTargetMark_ = new QGraphicsEllipseItem(chart);
        for (auto* item : {static_cast<QGraphicsItem*>(measureLine_),
                           static_cast<QGraphicsItem*>(measureAnchorMark_),
                           static_cast<QGraphicsItem*>(measureTargetMark_)}) {
            item->setZValue(1100);
            item->setAcceptedMouseButtons(Qt::NoButton);
            item->hide();
        }
        connect(chart, &QChart::plotAreaChanged, this, [this] { UpdateMeasurementOverlay(); });
        connect(xAxis_, &QValueAxis::rangeChanged, this, [this] { UpdateMeasurementOverlay(); });
        connect(yAxis_, &QValueAxis::rangeChanged, this, [this] { UpdateMeasurementOverlay(); });
        layout->addWidget(chartView_, 1);
        // Stable-width labels break the label-width/aspect-range feedback loop,
        // while Qt retains ownership of layout and series/axis transforms.
        connect(chart, &QChart::plotAreaChanged, this, [this] {
            ApplyPlotGridStyle(chartView_->chart(), denseGrid_, theme_);
            ScheduleEqualAspect();
        });
        const auto rangeChanged = [this] {
            if (applyingAspect_ || !equalAspect_->isChecked()) return;
            baseXMin_ = xAxis_->min(); baseXMax_ = xAxis_->max();
            baseYMin_ = yAxis_->min(); baseYMax_ = yAxis_->max();
            ScheduleEqualAspect();
        };
        connect(xAxis_, &QValueAxis::rangeChanged, this, rangeChanged);
        connect(yAxis_, &QValueAxis::rangeChanged, this, rangeChanged);
    } else {
        canvas3D_ = new Trajectory3DCanvas(this);
        canvas3D_->setObjectName(QStringLiteral("trajectory3DCanvas_%1").arg(plotId_));
        canvas3D_->setAcceptDrops(true);
        canvas3D_->installEventFilter(this);
        layout->addWidget(canvas3D_, 1);
    }

    timeReadout_ = new QLabel(chartView_ ? chartView_->viewport() : static_cast<QWidget*>(canvas3D_));
    timeReadout_->setObjectName("trajectoryTimeCursor");
    timeReadout_->setTextFormat(Qt::PlainText);
    timeReadout_->setAttribute(Qt::WA_TransparentForMouseEvents);
    timeReadout_->setStyleSheet(BuildReadoutStyleSheet(theme_));
    timeReadout_->move(8, 4);
    timeReadout_->hide();
    extrema_ = new QLabel(this);
    extrema_->setObjectName(QStringLiteral("trajectoryExtrema"));
    extrema_->setTextFormat(Qt::PlainText);
    extrema_->setWordWrap(true);
    QFont extremaFont = extrema_->font();
    extremaFont.setPointSizeF(std::max(8.0, extremaFont.pointSizeF() - 2.0));
    extrema_->setFont(extremaFont);
    layout->addWidget(extrema_);
    status_ = new QLabel(tr("请加载格式并选择坐标数据列"), this);
    status_->setObjectName(QStringLiteral("trajectoryStatus_%1").arg(plotId_));
    layout->addWidget(status_);
    connect(autoRange_, &QCheckBox::toggled, this, [this](bool enabled) {
        if (enabled) Render();
    });
    connect(equalAspect_, &QCheckBox::toggled, this, [this](bool enabled) {
        if (!xAxis_ || !yAxis_) return;
        if (enabled) {
            baseXMin_ = xAxis_->min(); baseXMax_ = xAxis_->max();
            baseYMin_ = yAxis_->min(); baseYMax_ = yAxis_->max();
            ScheduleEqualAspect();
        } else {
            applyingAspect_ = true;
            xAxis_->setRange(baseXMin_, baseXMax_); yAxis_->setRange(baseYMin_, baseYMax_);
            applyingAspect_ = false;
            if (autoRange_->isChecked()) Render();
        }
    });
    AddTrack();
    SetTheme(theme_);
}

qsizetype TrajectoryPlotWidget::HistoryPointCount(int trackIndex) const {
    if (trackIndex < 0 || trackIndex >= tracks_.size()) return 0;
    return dimension_ == TrajectoryDimension::TwoD
        ? tracks_[trackIndex].history2D.size() : tracks_[trackIndex].history3D.size();
}

QVector<int> TrajectoryPlotWidget::SelectedSignalIndices() const {
    QVector<int> indices;
    const auto append = [&indices](const QComboBox* combo) {
        const int index = SelectedSignal(combo);
        if (index >= 0 && !indices.contains(index)) indices.append(index);
    };
    for (const auto& track : tracks_) {
        append(track.xCombo);
        append(track.yCombo);
        append(track.zCombo);
    }
    return indices;
}

QVector<QVector<int>> TrajectoryPlotWidget::SelectedSignalGroups() const {
    QVector<QVector<int>> result;
    for (const auto& track : tracks_) {
        QVector<int> group{SelectedSignal(track.xCombo), SelectedSignal(track.yCombo)};
        if (track.zCombo) group.append(SelectedSignal(track.zCombo));
        bool valid = true;
        for (int i = 0; i < group.size(); ++i) {
            valid = valid && group[i] >= 0;
            for (int j = 0; j < i; ++j) valid = valid && group[i] != group[j];
        }
        if (valid) result.append(group);
    }
    return result;
}

void TrajectoryPlotWidget::ConfigureSignals(const pat::FormatDefinition& format) {
    format_ = format;
    for (auto& track : tracks_) PopulateTrackCombos(track);
    ResetHistory();
}

void TrajectoryPlotWidget::SetDataSource(const QVector<pat::Series>* series,
                                         pat::TrajectoryPairing pairing) {
    source_ = series;
    pairing_ = pairing;
}

void TrajectoryPlotWidget::SetDisplayTransforms(
    const QHash<int, pat::DisplayTransform>& transforms) {
    transforms_ = transforms;
    Render();
}

void TrajectoryPlotWidget::SetTheme(const AppTheme& theme) {
    theme_ = theme;
    if (pointerReadout_) pointerReadout_->setStyleSheet(BuildReadoutStyleSheet(theme_));
    if (timeReadout_) timeReadout_->setStyleSheet(BuildReadoutStyleSheet(theme_));
    SetPlotOrder(plotOrder_);
    if (chartView_ && chartView_->chart()) {
        chartView_->setBackgroundBrush(theme_.canvasBackground);
        auto* chart = chartView_->chart();
        chart->legend()->setLabelColor(theme_.axisText);
        for (auto* axis : {xAxis_, yAxis_}) {
            if (!axis) continue;
            axis->setTitleBrush(QBrush(theme_.axisText));
            axis->setLabelsColor(theme_.axisText);
            axis->setLinePenColor(theme_.axisLine);
            axis->setGridLineColor(theme_.gridLine);
        }
    }
    SetDenseGrid(denseGrid_);
    Ensure2DSeries();
    Render();
}

void TrajectoryPlotWidget::SetPlotOrder(int position) {
    plotOrder_ = position;
    const bool even = position % 2 == 0;
    const auto panel = even ? theme_.chartBackgroundEven : theme_.chartBackgroundOdd;
    const auto surface = even ? theme_.plotBackgroundEven : theme_.plotBackgroundOdd;
    setStyleSheet(QStringLiteral("QFrame#%1 { background: %2; border: 0; }")
                      .arg(objectName(), panel.name()));
    if (chartView_ && chartView_->chart()) {
        auto* chart = chartView_->chart();
        chart->setBackgroundRoundness(0.0);
        chart->setBackgroundBrush(panel);
        chart->setBackgroundPen(QPen(Qt::NoPen));
        chart->setPlotAreaBackgroundBrush(surface);
    }
    if (canvas3D_) {
        auto canvasTheme = theme_;
        canvasTheme.plotBackgroundEven = surface;
        canvas3D_->SetTheme(canvasTheme);
    }
}

int TrajectoryPlotWidget::BestSignal(bool longitude, bool latitude, bool altitude) const {
    int best = -1;
    int bestScore = -1;
    for (int i = 0; i < static_cast<int>(format_.signalFormats.size()); ++i) {
        const int score = CoordinateScore(format_.signalFormats[static_cast<size_t>(i)].DisplayName(),
                                          longitude, latitude, altitude);
        if (score > bestScore) {
            bestScore = score;
            best = i;
        }
    }
    if (best >= 0) return best;
    const int fallback = longitude ? 0 : (latitude ? 1 : 2);
    return fallback < static_cast<int>(format_.signalFormats.size()) ? fallback : -1;
}

void TrajectoryPlotWidget::AddTrack(const TrackSnapshot* snapshot) {
    TrackState track;
    track.id = nextTrackId_++;
    track.row = new QWidget(trackRows_);
    auto* rowLayout = new QHBoxLayout(track.row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    track.label = new QLabel(tr("轨迹 %1").arg(tracks_.size() + 1), track.row);
    track.visible = new QCheckBox(tr("显示"), track.row);
    track.visible->setObjectName(QStringLiteral("trajectoryTrackVisible_%1_%2").arg(plotId_).arg(track.id));
    track.visible->setChecked(!snapshot || snapshot->visible);
    track.visible->setToolTip(tr("仅控制显示，保留信号选择与轨迹历史"));
    rowLayout->addWidget(track.visible);
    connect(track.visible, &QCheckBox::toggled, this, [this] { Render(); });
    track.groupCombo = new QComboBox(track.row);
    track.xCombo = new QComboBox(track.row);
    track.yCombo = new QComboBox(track.row);
    if (dimension_ == TrajectoryDimension::ThreeD) track.zCombo = new QComboBox(track.row);
    const bool primary = plotId_ == 0 && track.id == 0;
    track.groupCombo->setObjectName(primary ? QStringLiteral("trajectoryGroupCombo")
                                            : QStringLiteral("trajectoryGroupCombo_%1_%2").arg(plotId_).arg(track.id));
    track.xCombo->setObjectName(primary ? QStringLiteral("trajectoryXCombo")
                                        : QStringLiteral("trajectoryXCombo_%1_%2").arg(plotId_).arg(track.id));
    track.yCombo->setObjectName(primary ? QStringLiteral("trajectoryYCombo")
                                        : QStringLiteral("trajectoryYCombo_%1_%2").arg(plotId_).arg(track.id));
    if (track.zCombo) {
        track.zCombo->setObjectName(primary ? QStringLiteral("trajectoryZCombo")
                                            : QStringLiteral("trajectoryZCombo_%1_%2").arg(plotId_).arg(track.id));
    }
    ConfigureSearchableCombo(track.groupCombo, tr("搜索分组"), false);
    ConfigureSearchableCombo(track.xCombo, tr("搜索 X 信号"));
    ConfigureSearchableCombo(track.yCombo, tr("搜索 Y 信号"));
    ConfigureSearchableCombo(track.zCombo, tr("搜索 Z 信号"));
    rowLayout->addWidget(track.label);
    rowLayout->addWidget(new QLabel(tr("分组"), track.row));
    rowLayout->addWidget(track.groupCombo, 1);
    rowLayout->addWidget(new QLabel(tr("X"), track.row));
    rowLayout->addWidget(track.xCombo, 1);
    rowLayout->addWidget(new QLabel(tr("Y"), track.row));
    rowLayout->addWidget(track.yCombo, 1);
    if (track.zCombo) {
        rowLayout->addWidget(new QLabel(tr("Z"), track.row));
        rowLayout->addWidget(track.zCombo, 1);
    }
    auto* removeTrackButton = new QToolButton(track.row);
    removeTrackButton->setIcon(style()->standardIcon(QStyle::SP_TitleBarCloseButton));
    removeTrackButton->setAutoRaise(true);
    removeTrackButton->setToolTip(tr("移除本轨迹（临时隐藏请取消勾选显示）"));
    removeTrackButton->setAccessibleName(tr("移除轨迹"));
    removeTrackButton->setObjectName(QStringLiteral("removeTrajectoryTrack_%1_%2").arg(plotId_).arg(track.id));
    rowLayout->addWidget(removeTrackButton);
    trackRows_->layout()->addWidget(track.row);
    const int trackId = track.id;
    tracks_.append(track);
    auto changed = [this, trackId]() {
        ResetTrackHistory(trackId);
        emit SignalsChanged();
        CaptureData();
        Render();
    };
    connect(track.xCombo, &QComboBox::currentIndexChanged, this, changed);
    connect(track.yCombo, &QComboBox::currentIndexChanged, this, changed);
    if (track.zCombo) connect(track.zCombo, &QComboBox::currentIndexChanged, this, changed);
    connect(track.groupCombo, &QComboBox::currentIndexChanged, this,
            [this, trackId](int index) {
        if (index >= 0) HandleTrackGroupChanged(trackId);
    });
    connect(removeTrackButton, &QToolButton::clicked, this, [this, trackId]() { RemoveTrack(trackId); });
    PopulateTrackCombos(tracks_.last(), snapshot);
    if (snapshot) {
        tracks_.last().history2D = snapshot->history2D;
        tracks_.last().history3D = snapshot->history3D;
        tracks_.last().lastSampleKey = snapshot->lastSampleKey;
    }
    RebuildTrackRows();
    Ensure2DSeries();
}

void TrajectoryPlotWidget::RemoveTrack(int trackId) {
    if (tracks_.size() <= 1) return;
    for (int i = 0; i < tracks_.size(); ++i) {
        if (tracks_[i].id != trackId) continue;
        if (chartView_ && chartView_->chart()) {
            if (tracks_[i].line) chartView_->chart()->removeSeries(tracks_[i].line);
            if (tracks_[i].current) chartView_->chart()->removeSeries(tracks_[i].current);
            if (tracks_[i].cursor) chartView_->chart()->removeSeries(tracks_[i].cursor);
        }
        delete tracks_[i].line;
        delete tracks_[i].current;
        delete tracks_[i].cursor;
        delete tracks_[i].row;
        tracks_.removeAt(i);
        break;
    }
    RebuildTrackRows();
    Ensure2DSeries();
    Render();
    emit SignalsChanged();
}

void TrajectoryPlotWidget::PopulateTrackCombos(TrackState& track, const TrackSnapshot* snapshot) {
    const int x = snapshot ? snapshot->xSignal : BestSignal(true, false, false);
    const int y = snapshot ? snapshot->ySignal : BestSignal(false, true, false);
    const int z = snapshot ? snapshot->zSignal : BestSignal(false, false, true);

    QSignalBlocker blockGroup(track.groupCombo);
    track.groupCombo->clear();
    track.groupCombo->addItem(tr("全部分组 (%1)").arg(format_.signalFormats.size()), QString());
    QSet<QString> groupPaths;
    for (const auto& signal : format_.signalFormats) {
        const QString path = signal.groupPath.trimmed();
        if (path.isEmpty()) continue;
        const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        QString prefix;
        for (const auto& part : parts) {
            prefix = prefix.isEmpty() ? part : prefix + QLatin1Char('/') + part;
            groupPaths.insert(prefix);
        }
    }
    QStringList sortedGroups = groupPaths.values();
    sortedGroups.sort(Qt::CaseInsensitive);
    for (const auto& path : sortedGroups) {
        int count = 0;
        for (const auto& signal : format_.signalFormats) {
            if (SignalInGroup(signal, path)) ++count;
        }
        const QString description = format_.groupDescriptions.value(path).trimmed();
        const QString label = description.isEmpty()
            ? tr("%1 (%2)").arg(path).arg(count)
            : tr("%1 — %2 (%3)").arg(path, description).arg(count);
        track.groupCombo->addItem(label, path);
        track.groupCombo->setItemData(track.groupCombo->count() - 1, path, Qt::ToolTipRole);
    }

    QString commonGroup;
    bool commonGroupKnown = false;
    bool sameGroup = true;
    for (int signalIndex : {x, y, track.zCombo ? z : -1}) {
        if (signalIndex < 0 || signalIndex >= static_cast<int>(format_.signalFormats.size())) continue;
        const QString group = format_.signalFormats[static_cast<size_t>(signalIndex)].groupPath.trimmed();
        if (!commonGroupKnown) {
            commonGroup = group;
            commonGroupKnown = true;
        } else if (group != commonGroup) {
            sameGroup = false;
        }
    }
    const int groupIndex = sameGroup && commonGroupKnown
        ? track.groupCombo->findData(commonGroup) : 0;
    track.groupCombo->setCurrentIndex(groupIndex >= 0 ? groupIndex : 0);
    PopulateCoordinateCombos(track, x, y, z);
}

void TrajectoryPlotWidget::PopulateCoordinateCombos(TrackState& track, int xSignal,
                                                     int ySignal, int zSignal) {
    QSignalBlocker blockX(track.xCombo);
    QSignalBlocker blockY(track.yCombo);
    std::unique_ptr<QSignalBlocker> blockZ;
    if (track.zCombo) blockZ = std::make_unique<QSignalBlocker>(track.zCombo);
    const QString selectedGroup = track.groupCombo->currentIndex() >= 0
        ? track.groupCombo->currentData().toString() : QString();
    const auto fill = [this, &selectedGroup](QComboBox* combo) {
        if (!combo) return;
        combo->clear();
        combo->addItem(tr("请选择..."), -1);
        for (int i = 0; i < static_cast<int>(format_.signalFormats.size()); ++i) {
            const auto& signal = format_.signalFormats[static_cast<size_t>(i)];
            if (!SignalInGroup(signal, selectedGroup)) continue;
            const QString name = selectedGroup.isEmpty()
                ? signal.QualifiedDisplayName() : signal.DisplayName();
            const QString label = signal.unit.isEmpty() ? name
                : tr("%1 (%2)").arg(name, signal.unit);
            combo->addItem(label, i);
            combo->setItemData(combo->count() - 1, signal.DisplayName(), FieldNameRole);
            const QString tooltip = signal.description.trimmed().isEmpty()
                ? signal.groupPath : tr("%1\n%2").arg(signal.groupPath, signal.description);
            combo->setItemData(combo->count() - 1, tooltip, Qt::ToolTipRole);
        }
    };
    fill(track.xCombo);
    fill(track.yCombo);
    fill(track.zCombo);
    track.xCombo->setCurrentIndex(std::max(0, track.xCombo->findData(xSignal)));
    track.yCombo->setCurrentIndex(std::max(0, track.yCombo->findData(ySignal)));
    if (track.zCombo) track.zCombo->setCurrentIndex(std::max(0, track.zCombo->findData(zSignal)));
}

void TrajectoryPlotWidget::HandleTrackGroupChanged(int trackId) {
    for (auto& track : tracks_) {
        if (track.id != trackId) continue;
        const int x = SelectedSignal(track.xCombo);
        const int y = SelectedSignal(track.yCombo);
        const int z = SelectedSignal(track.zCombo);
        PopulateCoordinateCombos(track, x, y, z);
        ResetTrackHistory(trackId);
        emit SignalsChanged();
        CaptureData();
        Render();
        return;
    }
}

void TrajectoryPlotWidget::ResetTrackHistory(int trackId) {
    for (auto& track : tracks_) {
        if (track.id != trackId) continue;
        track.history2D.clear();
        track.history3D.clear();
        track.lastSampleKey = -1.0;
        return;
    }
}

void TrajectoryPlotWidget::RebuildTrackRows() {
    for (int i = 0; i < tracks_.size(); ++i) {
        tracks_[i].label->setText(tr("轨迹 %1").arg(i + 1));
        if (auto* button = tracks_[i].row->findChild<QToolButton*>()) {
            button->setEnabled(tracks_.size() > 1);
        }
    }
    if (chartView_ && chartView_->chart()) chartView_->chart()->legend()->setVisible(tracks_.size() > 1);
}

void TrajectoryPlotWidget::Ensure2DSeries() {
    if (!chartView_ || !chartView_->chart()) return;
    auto* chart = chartView_->chart();
    for (int i = 0; i < tracks_.size(); ++i) {
        auto& track = tracks_[i];
        const qsizetype colorCount = std::max<qsizetype>(1, theme_.seriesColors.size());
        const QColor color = theme_.seriesColors.value(i % colorCount, theme_.axisText);
        if (!track.line) {
            track.line = new QLineSeries(chart);
            chart->addSeries(track.line);
            track.line->attachAxis(xAxis_);
            track.line->attachAxis(yAxis_);
        }
        QPen pen(color, theme_.seriesLineWidth);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        track.line->setPen(pen);
        if (!track.current) {
            track.current = new QScatterSeries(chart);
            track.current->setMarkerSize(10.0);
            chart->addSeries(track.current);
            track.current->attachAxis(xAxis_);
            track.current->attachAxis(yAxis_);
            for (auto* marker : chart->legend()->markers(track.current)) marker->setVisible(false);
        }
        track.current->setColor(color);
        track.current->setBorderColor(theme_.guideOutline);
        if (!track.cursor) {
            track.cursor = new QScatterSeries(chart);
            track.cursor->setObjectName("trajectoryTimeCursorPoint");
            track.cursor->setMarkerSize(16);
            track.cursor->setColor(Qt::yellow);
            track.cursor->setBorderColor(QColor("#171c22"));
            track.cursor->setPen(QPen(QColor("#171c22"), 3));
            chart->addSeries(track.cursor);
            track.cursor->attachAxis(xAxis_);
            track.cursor->attachAxis(yAxis_);
            track.cursor->hide();
        }
        for (auto* marker : chart->legend()->markers(track.cursor)) marker->setVisible(false);
    }
    chart->legend()->setVisible(tracks_.size() > 1);
}

QString TrajectoryPlotWidget::TrackName(const TrackState& track) const {
    const QString x = track.xCombo ? track.xCombo->currentText() : QString();
    const QString y = track.yCombo ? track.yCombo->currentText() : QString();
    const QString z = track.zCombo ? track.zCombo->currentText() : QString();
    return dimension_ == TrajectoryDimension::TwoD
        ? tr("%1 / %2").arg(x, y) : tr("%1 / %2 / %3").arg(x, y, z);
}

void TrajectoryPlotWidget::CaptureData() {
    if (!source_) return;
    for (auto& track : tracks_) {
        const int x = SelectedSignal(track.xCombo);
        const int y = SelectedSignal(track.yCombo);
        const int z = SelectedSignal(track.zCombo);
        if (x < 0 || y < 0 || x >= source_->size() || y >= source_->size() || x == y) continue;
        if (dimension_ == TrajectoryDimension::TwoD) {
            const auto paired = pat::PairTrajectorySamplesWithKeys(source_->at(x), source_->at(y), pairing_);
            if (pairing_ != pat::TrajectoryPairing::SampleIndex) {
                track.history2D = paired;
                track.lastSampleKey = paired.isEmpty() ? -1.0 : paired.last().sampleKey;
            } else {
                for (const auto& point : paired) {
                    if (point.sampleKey > track.lastSampleKey) track.history2D.append(point);
                }
                if (!paired.isEmpty()) track.lastSampleKey = std::max(track.lastSampleKey,
                                                                      paired.last().sampleKey);
            }
        } else {
            if (z < 0 || z >= source_->size() || z == x || z == y) continue;
            const auto paired = pat::PairTrajectorySamples3D(source_->at(x), source_->at(y),
                                                             source_->at(z), pairing_);
            if (pairing_ != pat::TrajectoryPairing::SampleIndex) {
                track.history3D = paired;
                track.lastSampleKey = paired.isEmpty() ? -1.0 : paired.last().sampleKey;
            } else {
                for (const auto& point : paired) {
                    if (point.sampleKey > track.lastSampleKey) track.history3D.append(point);
                }
                if (!paired.isEmpty()) track.lastSampleKey = std::max(track.lastSampleKey,
                                                                      paired.last().sampleKey);
            }
        }
    }
}

void TrajectoryPlotWidget::Render() {
    if (auto* toggle = findChild<QCheckBox*>(QStringLiteral("trajectoryShowAll"))) {
        const QSignalBlocker blocker(toggle);
        const int visible = std::count_if(tracks_.begin(), tracks_.end(), [](const TrackState& track) { return track.visible->isChecked(); });
        toggle->setCheckState(visible == 0 ? Qt::Unchecked : visible == tracks_.size() ? Qt::Checked : Qt::PartiallyChecked);
    }
    if (dimension_ == TrajectoryDimension::TwoD) Render2D();
    else Render3D();
    for (auto& track : tracks_) {
        std::stable_sort(track.cursorSamples.begin(), track.cursorSamples.end(),
            [](const auto& a, const auto& b) { return a.sampleKey < b.sampleKey; });
    }
    UpdateTimeCursor();
}

void TrajectoryPlotWidget::SetTimeWindow(double start, double end) {
    if (windowStart_ == start && windowEnd_ == end) return;
    ClearTimeCursor();
    windowStart_ = start;
    windowEnd_ = end;
    Render();
}

double TrajectoryPlotWidget::SampleTime(double sampleKey, int xSignal) const {
    double time = sampleKey;
    if (pairing_ == pat::TrajectoryPairing::RecordOrder && source_
        && xSignal >= 0 && xSignal < source_->size()) {
        const auto& samples = source_->at(xSignal).samples;
        const qsizetype index = static_cast<qsizetype>(sampleKey);
        if (index < 0 || index >= samples.size()) return std::numeric_limits<double>::quiet_NaN();
        time = samples[index].x();
    }
    return time;
}

bool TrajectoryPlotWidget::InTimeWindow(double sampleKey, int xSignal) const {
    const double time = SampleTime(sampleKey, xSignal);
    return time >= windowStart_ && time <= windowEnd_;
}

void TrajectoryPlotWidget::SetTimeCursor(double time) {
    cursorTime_ = time;
    UpdateTimeCursor();
}

void TrajectoryPlotWidget::ClearTimeCursor() {
    cursorTime_ = std::numeric_limits<double>::quiet_NaN();
    UpdateTimeCursor();
}

void TrajectoryPlotWidget::UpdateTimeCursor() {
    QVector<pat::TrajectoryPoint3D> points3D;
    QStringList values;
    const bool active = std::isfinite(cursorTime_) && cursorTime_ >= windowStart_ && cursorTime_ <= windowEnd_;
    for (auto& track : tracks_) {
        if (track.cursor) { track.cursor->clear(); track.cursor->hide(); }
        const auto& points = track.cursorSamples;
        if (!active || !track.visible->isChecked() || points.isEmpty()
            || cursorTime_ < points.first().sampleKey || cursorTime_ > points.last().sampleKey) continue;
        auto it = std::lower_bound(points.begin(), points.end(), cursorTime_,
            [](const auto& point, double time) { return point.sampleKey < time; });
        if (it == points.end()) --it;
        if (it != points.begin() && cursorTime_ - (it-1)->sampleKey <= it->sampleKey - cursorTime_) --it;
        if (track.cursor) {
            track.cursor->replace(QVector<QPointF>{{it->x, it->y}});
            track.cursor->show();
            for (auto* marker : chartView_->chart()->legend()->markers(track.cursor)) marker->setVisible(false);
        } else points3D.append(*it);
        QString text = tr("#%1  t: %2  X: %3  Y: %4").arg(&track - tracks_.data() + 1)
            .arg(it->sampleKey, 0, 'g', 10).arg(it->x, 0, 'g', 10).arg(it->y, 0, 'g', 10);
        if (canvas3D_) text += tr("  Z: %1").arg(it->z, 0, 'g', 10);
        values.append(text);
    }
    if (canvas3D_) canvas3D_->SetCursorPoints(std::move(points3D));
    if (chartView_) chartView_->viewport()->update();
    if (!timeReadout_) return;
    timeReadout_->setVisible(active);
    if (!active) return;
    timeReadout_->setText(tr("时间游标: %1 · 最近有效配对点\n").arg(cursorTime_, 0, 'g', 10)
        + (values.isEmpty() ? tr("此时间无可用轨迹点") : values.join('\n')));
    timeReadout_->setMaximumWidth(std::max(1, timeReadout_->parentWidget()->width()-16));
    timeReadout_->adjustSize();
    timeReadout_->raise();
}

void TrajectoryPlotWidget::ScheduleEqualAspect() {
    if (!equalAspect_->isChecked() || aspectPending_ || applyingAspect_) return;
    aspectPending_ = true;
    QTimer::singleShot(0, this, [this] { aspectPending_ = false; ApplyEqualAspect(); });
}

void TrajectoryPlotWidget::ApplyEqualAspect() {
    if (!chartView_ || !equalAspect_->isChecked() || applyingAspect_) return;
    const auto area = chartView_->chart()->plotArea();
    if (area.width() < 1 || area.height() < 1) return;
    const double unitsPerPixel = std::max((baseXMax_ - baseXMin_) / area.width(),
                                           (baseYMax_ - baseYMin_) / area.height());
    if (!std::isfinite(unitsPerPixel) || unitsPerPixel <= 0) return;
    const double cx = baseXMin_ * .5 + baseXMax_ * .5, cy = baseYMin_ * .5 + baseYMax_ * .5;
    const double hx = unitsPerPixel * area.width() * .5, hy = unitsPerPixel * area.height() * .5;
    if (!std::isfinite(cx-hx) || !std::isfinite(cx+hx) || !std::isfinite(cy-hy) || !std::isfinite(cy+hy)) return;
    applyingAspect_ = true;
    xAxis_->setRange(cx-hx, cx+hx); yAxis_->setRange(cy-hy, cy+hy);
    UpdateAxisTitles();
    applyingAspect_ = false;
}

void TrajectoryPlotWidget::UpdateExtrema() {
    QStringList lines;
    for (const auto& track : tracks_) {
        if (!track.visible->isChecked()) continue;
        const int x = SelectedSignal(track.xCombo), y = SelectedSignal(track.yCombo);
        const int z = SelectedSignal(track.zCombo);
        std::array<double, 3> low{INFINITY, INFINITY, INFINITY};
        std::array<double, 3> high{-INFINITY, -INFINITY, -INFINITY};
        const int dimensions = dimension_ == TrajectoryDimension::TwoD ? 2 : 3;
        const auto collect = [&](double key, double a, double b, double c) {
            if (!InTimeWindow(key, x)) return;
            const std::array<double, 3> values{transforms_.value(x).Apply(a),
                transforms_.value(y).Apply(b), transforms_.value(z).Apply(c)};
            for (int i = 0; i < dimensions; ++i) if (!std::isfinite(values[i])) return;
            for (int i = 0; i < dimensions; ++i) {
                low[i] = std::min(low[i], values[i]); high[i] = std::max(high[i], values[i]);
            }
        };
        if (dimensions == 2)
            for (const auto& p : track.history2D) collect(p.sampleKey, p.value.x(), p.value.y(), 0);
        else
            for (const auto& p : track.history3D) collect(p.sampleKey, p.x, p.y, p.z);
        QStringList maxima, minima;
        for (int i = 0; i < dimensions; ++i) {
            const QString axis = QString(QChar('X' + i)) + QStringLiteral("=");
            maxima.append(axis + (std::isfinite(high[i]) ? QString::number(high[i], 'g', 10) : QStringLiteral("—")));
            minima.append(axis + (std::isfinite(low[i]) ? QString::number(low[i], 'g', 10) : QStringLiteral("—")));
        }
        const QString prefix = tracks_.size() > 1 ? QStringLiteral("#%1 ").arg(&track - tracks_.constData() + 1) : QString{};
        lines.append(prefix + "max: " + maxima.join("  ") + "\n" + prefix + "min: " + minima.join("  "));
    }
    extrema_->setText(lines.isEmpty() ? tr("当前区间无可见轨迹") : lines.join('\n'));
    extrema_->setToolTip(tr("当前时间区间内的已载入数据极值（显示变换后、绘图抽稀前）；X/Y/Z 单位见坐标选择框。"));
}

void TrajectoryPlotWidget::Render2D() {
    if (!chartView_ || !xAxis_ || !yAxis_) return;
    ClearMeasurement();
    Ensure2DSeries();
    bool hasRange = false;
    double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
    qsizetype historyCount = 0;
    qsizetype drawnCount = 0;
    for (int i = 0; i < tracks_.size(); ++i) {
        auto& track = tracks_[i];
        const bool visible = track.visible->isChecked();
        track.cursorSamples.clear();
        track.line->setVisible(visible);
        track.current->setVisible(visible);
        if (!visible) continue;
        const int xSignal = SelectedSignal(track.xCombo);
        const int ySignal = SelectedSignal(track.yCombo);
        const auto xTransform = transforms_.value(xSignal, pat::DisplayTransform{});
        const auto yTransform = transforms_.value(ySignal, pat::DisplayTransform{});
        QVector<QPointF> displayed;
        displayed.reserve(track.history2D.size());
        for (const auto& sample : track.history2D) {
            if (!InTimeWindow(sample.sampleKey, xSignal)) continue;
            const QPointF point(xTransform.Apply(sample.value.x()),
                                yTransform.Apply(sample.value.y()));
            if (!std::isfinite(point.x()) || !std::isfinite(point.y())) continue;
            displayed.append(point);
            track.cursorSamples.append({SampleTime(sample.sampleKey, xSignal), point.x(), point.y(), 0});
            if (!hasRange) {
                minX = maxX = point.x(); minY = maxY = point.y(); hasRange = true;
            } else {
                minX = std::min(minX, point.x()); maxX = std::max(maxX, point.x());
                minY = std::min(minY, point.y()); maxY = std::max(maxY, point.y());
            }
        }
        const auto drawn = pat::DecimateTrajectory(displayed, kMaxDrawPointsPerTrack);
        track.line->replace(drawn);
        track.line->setName(TrackName(track));
        track.current->setName(tr("当前位置: %1").arg(TrackName(track)));
        track.current->replace(displayed.isEmpty() ? QVector<QPointF>{}
                                                   : QVector<QPointF>{displayed.last()});
        historyCount += displayed.size();
        drawnCount += drawn.size();
    }
    if (hasRange && autoRange_->isChecked()) {
        applyingAspect_ = true;
        std::tie(baseXMin_, baseXMax_) = PaddedRange(minX, maxX);
        std::tie(baseYMin_, baseYMax_) = PaddedRange(minY, maxY);
        if (!equalAspect_->isChecked()) {
            xAxis_->setRange(baseXMin_, baseXMax_);
            yAxis_->setRange(baseYMin_, baseYMax_);
        }
        applyingAspect_ = false;
        ApplyEqualAspect();
    }
    UpdateAxisTitles();
    UpdateExtrema();
    status_->setText(hasRange
        ? tr("%1 条轨迹；区间点 %2；绘制点 %3")
              .arg(tracks_.size()).arg(historyCount).arg(drawnCount)
        : pairing_ == pat::TrajectoryPairing::OfflineTimestamp
            ? tr("当前区间无同一时刻的 X/Y 采样") : tr("当前区间没有有效的 X/Y 配对数据"));
}

void TrajectoryPlotWidget::UpdateAxisTitles() {
    const QStringList titles = tracks_.size() == 1
        ? QStringList{tracks_.first().xCombo->currentText(), tracks_.first().yCombo->currentText()}
        : QStringList{tr("X（各轨迹见图例）"), tr("Y（各轨迹见图例）")};
    int i = 0;
    for (auto* axis : {xAxis_, yAxis_}) {
        QString title = titles[i++];
        const auto* compact = dynamic_cast<CompactValueAxis*>(axis);
        if (compact && !compact->Annotation().isEmpty()) title += QStringLiteral(" — ") + compact->Annotation();
        if (axis->titleText() != title) axis->setTitleText(title);
    }
}

void TrajectoryPlotWidget::Render3D() {
    if (!canvas3D_) return;
    QVector<Trajectory3DCanvas::Track> rendered;
    qsizetype historyCount = 0;
    qsizetype drawnCount = 0;
    for (int i = 0; i < tracks_.size(); ++i) {
        auto& track = tracks_[i];
        track.cursorSamples.clear();
        if (!track.visible->isChecked()) continue;
        const int xSignal = SelectedSignal(track.xCombo);
        const int ySignal = SelectedSignal(track.yCombo);
        const int zSignal = SelectedSignal(track.zCombo);
        const auto xTransform = transforms_.value(xSignal, pat::DisplayTransform{});
        const auto yTransform = transforms_.value(ySignal, pat::DisplayTransform{});
        const auto zTransform = transforms_.value(zSignal, pat::DisplayTransform{});
        QVector<pat::TrajectoryPoint3D> displayed;
        displayed.reserve(track.history3D.size());
        for (const auto& point : track.history3D) {
            if (!InTimeWindow(point.sampleKey, xSignal)) continue;
            const double x = xTransform.Apply(point.x), y = yTransform.Apply(point.y), z = zTransform.Apply(point.z);
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) continue;
            displayed.append({point.sampleKey, x, y, z});
            track.cursorSamples.append({SampleTime(point.sampleKey, xSignal), x, y, z});
        }
        const auto drawn = pat::DecimateTrajectory3D(displayed, kMaxDrawPointsPerTrack);
        const qsizetype colorCount = std::max<qsizetype>(1, theme_.seriesColors.size());
        rendered.append({TrackName(track),
                         theme_.seriesColors.value(i % colorCount, theme_.axisText), drawn});
        historyCount += displayed.size();
        drawnCount += drawn.size();
    }
    canvas3D_->SetTracks(std::move(rendered));
    UpdateExtrema();
    status_->setText(historyCount > 0
        ? tr("%1 条三维轨迹；区间点 %2；绘制点 %3；三轴分别归一化")
              .arg(tracks_.size()).arg(historyCount).arg(drawnCount)
        : pairing_ == pat::TrajectoryPairing::OfflineTimestamp
            ? tr("当前区间无同一时刻的 X/Y/Z 采样") : tr("当前区间没有有效的 X/Y/Z 配对数据"));
}

void TrajectoryPlotWidget::ResetHistory() {
    for (auto& track : tracks_) {
        track.history2D.clear();
        track.history3D.clear();
        track.lastSampleKey = -1.0;
    }
    Render();
}

QVector<TrajectoryPlotWidget::TrackSnapshot> TrajectoryPlotWidget::Snapshots() const {
    QVector<TrackSnapshot> result;
    result.reserve(tracks_.size());
    for (const auto& track : tracks_) {
        result.append({SelectedSignal(track.xCombo), SelectedSignal(track.yCombo),
                       SelectedSignal(track.zCombo),
                       track.history2D, track.history3D, track.lastSampleKey, track.visible->isChecked()});
    }
    return result;
}

void TrajectoryPlotWidget::AppendSnapshots(const QVector<TrackSnapshot>& snapshots) {
    for (const auto& snapshot : snapshots) AddTrack(&snapshot);
    RebuildTrackRows();
    Render();
}

void TrajectoryPlotWidget::SetRemoveEnabled(bool enabled) {
    if (auto* button = findChild<QToolButton*>(QStringLiteral("removeTrajectoryPlot_%1").arg(plotId_))) {
        button->setEnabled(enabled);
        button->setToolTip(enabled ? tr("删除本子图及其会话轨迹历史")
                                   : tr("当前子图暂不能删除"));
    }
}

bool TrajectoryPlotWidget::DecodeDrag(const QMimeData* mime, int& sourceId,
                                      TrajectoryDimension& dimension, bool& reorder) const {
    if (!mime || !mime->hasFormat(kTrajectoryPlotMime)) return false;
    QByteArray payload = mime->data(kTrajectoryPlotMime);
    QDataStream stream(&payload, QIODevice::ReadOnly);
    int dimensionValue = 0;
    stream >> sourceId >> dimensionValue;
    reorder = false;
    if (!stream.atEnd()) stream >> reorder;
    dimension = static_cast<TrajectoryDimension>(dimensionValue);
    return stream.status() == QDataStream::Ok;
}

bool TrajectoryPlotWidget::HandleDragEnter(QDragEnterEvent* event) {
    int sourceId = -1;
    TrajectoryDimension dimension;
    bool reorder = false;
    if (!DecodeDrag(event->mimeData(), sourceId, dimension, reorder) || sourceId == plotId_) return false;
    if (!reorder && dimension != dimension_) {
        status_->setText(tr("二维与三维子图使用不同坐标系，不能合并"));
        event->ignore();
        return true;
    }
    event->setDropAction(Qt::MoveAction);
    event->accept();
    return true;
}

bool TrajectoryPlotWidget::HandleDragMove(QDragMoveEvent* event) {
    int sourceId = -1;
    TrajectoryDimension dimension;
    bool reorder = false;
    if (!DecodeDrag(event->mimeData(), sourceId, dimension, reorder) || sourceId == plotId_
        || (!reorder && dimension != dimension_)) return false;
    event->setDropAction(Qt::MoveAction);
    event->accept();
    return true;
}

bool TrajectoryPlotWidget::HandleDrop(QDropEvent* event) {
    int sourceId = -1;
    TrajectoryDimension dimension;
    bool reorder = false;
    if (!DecodeDrag(event->mimeData(), sourceId, dimension, reorder) || sourceId == plotId_
        || (!reorder && dimension != dimension_)) return false;
    if (reorder) emit ReorderRequested(sourceId, plotId_);
    else emit MergeRequested(sourceId, plotId_);
    event->setDropAction(Qt::MoveAction);
    event->accept();
    return true;
}

void TrajectoryPlotWidget::SetGeographicMode() {
    if (coordinateMode_) coordinateMode_->setCurrentIndex(1);
}

void TrajectoryPlotWidget::ClearMeasurement() {
    hasMeasureAnchor_ = measureLocked_ = measureTargetSnapped_ = false;
    if (measureLine_) measureLine_->hide();
    if (measureAnchorMark_) measureAnchorMark_->hide();
    if (measureTargetMark_) measureTargetMark_->hide();
    if (measureReadout_) measureReadout_->hide();
}

bool TrajectoryPlotWidget::NearestMeasurementPoint(const QPointF& position, QPointF& value) const {
    double best = 18.0 * 18.0;
    bool found = false;
    auto* chart = chartView_->chart();
    const QRectF area = chart->plotArea();
    const double sx = area.width() / (xAxis_->max() - xAxis_->min());
    const double sy = area.height() / (yAxis_->max() - yAxis_->min());
    for (const auto& track : tracks_) {
        if (!track.visible->isChecked() || !track.line) continue;
        // Search the full, pre-decimation sample set, never interpolated line segments.
        for (const auto& sample : track.cursorSamples) {
            const QPointF point(sample.x, sample.y);
            const QPointF screen(area.left() + (point.x() - xAxis_->min()) * sx,
                                 area.bottom() - (point.y() - yAxis_->min()) * sy);
            if (!area.contains(screen)) continue;
            const QPointF delta = screen - position;
            const double distance = QPointF::dotProduct(delta, delta);
            if (distance <= best) { best = distance; value = point; found = true; }
        }
    }
    return found;
}

void TrajectoryPlotWidget::UpdateMeasurementOverlay() {
    if (!measureLine_ || !hasMeasureAnchor_) return;
    auto* chart = chartView_->chart();
    const QPointF a = chart->mapToPosition(measureAnchor_);
    const QPointF b = chart->mapToPosition(measureTarget_);
    const bool visible = chart->plotArea().contains(a) && chart->plotArea().contains(b);
    const QPen pen(theme_.guideLine, 1.0, Qt::DashLine);
    measureLine_->setPen(pen);
    measureLine_->setLine(QLineF(a, b));
    measureLine_->setVisible(visible);
    measureAnchorMark_->setRect(QRectF(a - QPointF(4, 4), QSizeF(8, 8)));
    measureTargetMark_->setRect(QRectF(b - QPointF(4, 4), QSizeF(8, 8)));
    for (auto* marker : {measureAnchorMark_, measureTargetMark_}) {
        marker->setPen(QPen(theme_.guideLine, 1));
        marker->setBrush(theme_.panelBackground);
        marker->setVisible(visible);
    }
    const int mode = coordinateMode_->currentIndex();
    const double distance = pat::CoordinateDistance(measureAnchor_, measureTarget_, mode != 0, mode == 2);
    const QString result = std::isfinite(distance)
        ? tr("%1 %2").arg(QString::number(distance, 'g', 8), mode ? tr("m（球面）") : tr("坐标单位"))
        : tr("经纬度无效，请检查轴与单位");
    measureReadout_->setText(tr("%1 → %2\n距离: %3%4")
        .arg(QStringLiteral("(%1, %2)").arg(measureAnchor_.x(), 0, 'g', 10).arg(measureAnchor_.y(), 0, 'g', 10),
             QStringLiteral("(%1, %2)").arg(measureTarget_.x(), 0, 'g', 10).arg(measureTarget_.y(), 0, 'g', 10),
             result, measureTargetSnapped_ ? tr(" · 采样点") : tr(" · 指针")));
    measureReadout_->setStyleSheet(BuildReadoutStyleSheet(theme_));
    measureReadout_->adjustSize();
    measureReadout_->move(6, 6);
    measureReadout_->show();
    measureReadout_->raise();
}

void TrajectoryPlotWidget::SetDenseGrid(bool enabled) {
    denseGrid_ = enabled;
    if (chartView_) ApplyPlotGridStyle(chartView_->chart(), denseGrid_, theme_);
    if (canvas3D_) canvas3D_->SetDenseGrid(enabled);
}

bool TrajectoryPlotWidget::eventFilter(QObject* watched, QEvent* event) {
    if (chartView_ && watched == chartView_->viewport()) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            const auto position = chartView_->chart()->mapFromScene(chartView_->mapToScene(mouse->position().toPoint()));
            if (mouse->button() == Qt::MiddleButton && chartView_->chart()->plotArea().contains(position)) {
                middlePanning_ = true; panLastPos_ = mouse->position().toPoint();
                if (pointerReadout_) pointerReadout_->hide();
                autoRange_->setChecked(false);
                chartView_->viewport()->setCursor(Qt::ClosedHandCursor);
                return true;
            }
        }
        if (event->type() == QEvent::MouseMove && middlePanning_) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->buttons() & Qt::MiddleButton) {
                const auto area = chartView_->chart()->plotArea();
                const QPoint delta = mouse->position().toPoint() - panLastPos_;
                panLastPos_ = mouse->position().toPoint();
                if (!area.isEmpty()) {
                    const double dx = -delta.x() * (xAxis_->max() - xAxis_->min()) / area.width();
                    const double dy = delta.y() * (yAxis_->max() - yAxis_->min()) / area.height();
                    applyingAspect_ = true;
                    xAxis_->setRange(xAxis_->min() + dx, xAxis_->max() + dx);
                    yAxis_->setRange(yAxis_->min() + dy, yAxis_->max() + dy);
                    baseXMin_ = xAxis_->min(); baseXMax_ = xAxis_->max();
                    baseYMin_ = yAxis_->min(); baseYMax_ = yAxis_->max();
                    applyingAspect_ = false;
                }
                return true;
            }
            middlePanning_ = false;
            chartView_->viewport()->setCursor(measureEnabled_->isChecked() ? Qt::CrossCursor : Qt::ArrowCursor);
        }
        if (event->type() == QEvent::MouseButtonRelease
            && static_cast<QMouseEvent*>(event)->button() == Qt::MiddleButton) {
            middlePanning_ = false;
            chartView_->viewport()->setCursor(measureEnabled_->isChecked() ? Qt::CrossCursor : Qt::ArrowCursor);
            return true;
        }
    }
    if (chartView_ && watched == chartView_->viewport() && measureEnabled_->isChecked()) {
        if (event->type() == QEvent::ContextMenu) {
            ClearMeasurement();
            return true;
        }
        if (event->type() == QEvent::MouseMove || event->type() == QEvent::MouseButtonPress) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (event->type() == QEvent::MouseButtonPress && mouse->button() == Qt::RightButton) {
                ClearMeasurement();
                return true;
            }
            const QPointF position = chartView_->chart()->mapFromScene(chartView_->mapToScene(mouse->position().toPoint()));
            if (chartView_->chart()->plotArea().contains(position)) {
                QPointF point = chartView_->chart()->mapToValue(position);
                const bool snapped = NearestMeasurementPoint(position, point);
                if (event->type() == QEvent::MouseButtonPress && mouse->button() == Qt::LeftButton && snapped) {
                    if (!hasMeasureAnchor_ || measureLocked_) {
                        measureAnchor_ = point;
                        hasMeasureAnchor_ = true;
                        measureLocked_ = false;
                    } else measureLocked_ = true;
                    measureTarget_ = point;
                    measureTargetSnapped_ = true;
                } else if (event->type() == QEvent::MouseMove && hasMeasureAnchor_ && !measureLocked_) {
                    measureTarget_ = point;
                    measureTargetSnapped_ = snapped;
                }
                UpdateMeasurementOverlay();
            }
            return true;
        }
        if (event->type() == QEvent::MouseButtonRelease || event->type() == QEvent::MouseButtonDblClick) return true;
    }
    if (chartView_ && watched == chartView_->viewport() && pointerReadout_) {
        if (event->type() == QEvent::Leave) pointerReadout_->hide();
        if (event->type() == QEvent::MouseMove) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            const QPointF position = chartView_->chart()->mapFromScene(chartView_->mapToScene(mouse->position().toPoint()));
            const bool inside = chartView_->chart()->plotArea().contains(position);
            pointerReadout_->setVisible(inside);
            if (inside && !chartView_->chart()->series().isEmpty()) {
                const auto value = chartView_->chart()->mapToValue(position, chartView_->chart()->series().first());
                pointerReadout_->setText(tr("鼠标坐标（非采样）X: %1  Y: %2").arg(QString::number(value.x(), 'g', 10), QString::number(value.y(), 'g', 10)));
                pointerReadout_->adjustSize();
                pointerReadout_->move(6, std::max(0, chartView_->viewport()->height() - pointerReadout_->height() - 4));
                pointerReadout_->raise();
            }
        }
    }
    if (event->type() == QEvent::ContextMenu) {
        auto* context = static_cast<QContextMenuEvent*>(event);
        auto* menu = new QMenu(this);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        auto* exportSamples = menu->addAction(tr("导出原始数据"), this, [this] {
            emit ExportSamplesRequested(SelectedSignalIndices());
        });
        exportSamples->setEnabled(!SelectedSignalIndices().isEmpty());
        auto* dense = menu->addAction(dimension_ == TrajectoryDimension::TwoD ? tr("密集纵轴刻度") : tr("密集网格"));
        dense->setObjectName("densePlotGrid");
        dense->setCheckable(true); dense->setChecked(denseGrid_);
        connect(dense, &QAction::toggled, this, &TrajectoryPlotWidget::SetDenseGrid);
        menu->addAction(tr("清空所有画布"), this, &TrajectoryPlotWidget::ClearAllDisplaysRequested)
            ->setObjectName("clearAllDisplays");
        if (dimension_ == TrajectoryDimension::TwoD) {
            menu->addAction(tr("还原视图"), this, [this] {
                autoRange_->setChecked(true);
                Render2D();
            })->setObjectName("resetTrajectoryView");
            menu->addAction(tr("放大 / 返回多子图"), this, [this] { emit FocusRequested(plotId_); });
            menu->addSeparator();
            auto* equal = menu->addAction(equalAspect_->text());
            equal->setCheckable(true);
            equal->setChecked(equalAspect_->isChecked());
            connect(equal, &QAction::toggled, equalAspect_, &QCheckBox::setChecked);
            auto* measure = menu->addAction(tr("测距"));
            measure->setCheckable(true);
            measure->setChecked(measureEnabled_->isChecked());
            connect(measure, &QAction::toggled, measureEnabled_, &QCheckBox::setChecked);
        }
        menu->popup(context->globalPos());
        context->accept();
        return true;
    }
    if (watched == headerTitle_) {
        if (event->type() == QEvent::MouseButtonDblClick) {
            if (static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
                headerTitle_->setCursor(Qt::OpenHandCursor);
                emit FocusRequested(plotId_);
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonPress) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                dragStart_ = mouse->position().toPoint();
                headerTitle_->setCursor(Qt::ClosedHandCursor);
                return true;
            }
        } else if (event->type() == QEvent::MouseMove) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if ((mouse->buttons() & Qt::LeftButton)
                && (mouse->position().toPoint() - dragStart_).manhattanLength()
                    >= QApplication::startDragDistance()) {
                auto* drag = new QDrag(this);
                auto* mime = new QMimeData;
                QByteArray payload;
                QDataStream stream(&payload, QIODevice::WriteOnly);
                stream << plotId_ << static_cast<int>(dimension_) << (dragStart_.x() < 20);
                mime->setData(kTrajectoryPlotMime, payload);
                drag->setMimeData(mime);
                headerTitle_->setCursor(Qt::OpenHandCursor);
                drag->exec(Qt::MoveAction);
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            headerTitle_->setCursor(Qt::OpenHandCursor);
            return true;
        }
    }
    if (event->type() == QEvent::DragEnter) return HandleDragEnter(static_cast<QDragEnterEvent*>(event));
    if (event->type() == QEvent::DragMove) return HandleDragMove(static_cast<QDragMoveEvent*>(event));
    if (event->type() == QEvent::Drop) return HandleDrop(static_cast<QDropEvent*>(event));
    return QFrame::eventFilter(watched, event);
}

void TrajectoryPlotWidget::dragEnterEvent(QDragEnterEvent* event) {
    if (!HandleDragEnter(event)) QFrame::dragEnterEvent(event);
}

void TrajectoryPlotWidget::dragMoveEvent(QDragMoveEvent* event) {
    if (!HandleDragMove(event)) QFrame::dragMoveEvent(event);
}

void TrajectoryPlotWidget::dropEvent(QDropEvent* event) {
    if (!HandleDrop(event)) QFrame::dropEvent(event);
}

TrajectoryView::TrajectoryView(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("trajectoryView"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(3, 3, 3, 3);
    layout->setSpacing(2);
    auto* actions = new QHBoxLayout;
    auto* add2D = new QPushButton(tr("新增二维子图"), this);
    add2D->setObjectName(QStringLiteral("addTrajectory2D"));
    auto* add3D = new QPushButton(tr("新增三维子图"), this);
    add3D->setObjectName(QStringLiteral("addTrajectory3D"));
    auto* addGeo = new QPushButton(tr("新增地理子图"), this);
    addGeo->setObjectName("addTrajectoryGeo");
    actions->addWidget(add2D);
    actions->addWidget(add3D);
    actions->addWidget(addGeo);
    actions->addStretch();
    layout->addLayout(actions);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* container = new QWidget(scroll);
    auto* containerLayout = new QVBoxLayout(container);
    containerLayout->setContentsMargins(0, 0, 0, 0);
    emptyState_ = new QLabel(tr("当前没有空间子图\n请使用上方“新增二维子图”或“新增三维子图”创建"),
                             container);
    emptyState_->setObjectName(QStringLiteral("emptyTrajectoryState"));
    emptyState_->setAlignment(Qt::AlignCenter);
    emptyState_->setMinimumHeight(260);
    containerLayout->addWidget(emptyState_, 1);
    splitter_ = new QSplitter(Qt::Vertical, container);
    splitter_->setChildrenCollapsible(false);
    splitter_->setHandleWidth(0);
    splitter_->setStyleSheet(QStringLiteral("QSplitter::handle:vertical { background: transparent; }"));
    containerLayout->addWidget(splitter_);
    scroll->setWidget(container);
    layout->addWidget(scroll, 1);

    refreshTimer_ = new QTimer(this);
    refreshTimer_->setSingleShot(true);
    refreshTimer_->setInterval(100);
    connect(refreshTimer_, &QTimer::timeout, this, &TrajectoryView::RefreshNow);
    connect(add2D, &QPushButton::clicked, this, [this]() { AddPlot(TrajectoryDimension::TwoD); });
    connect(addGeo, &QPushButton::clicked, this, [this]() {
        AddPlot(TrajectoryDimension::TwoD)->SetGeographicMode();
    });
    connect(add3D, &QPushButton::clicked, this, [this]() { AddPlot(TrajectoryDimension::ThreeD); });
    AddPlot(TrajectoryDimension::TwoD);
}

TrajectoryPlotWidget* TrajectoryView::AddPlot(TrajectoryDimension dimension) {
    focusedPlotId_ = -1;
    for (auto* existing : plots_) existing->show();
    auto* plot = new TrajectoryPlotWidget(nextPlotId_++, dimension, splitter_);
    plot->ConfigureSignals(format_);
    plot->SetDataSource(source_, pairing_);
    plot->SetDisplayTransforms(transforms_);
    plot->SetTheme(theme_);
    plot->SetTimeWindow(windowStart_, windowEnd_);
    connect(plot, &TrajectoryPlotWidget::RemoveRequested, this, &TrajectoryView::RemovePlot);
    connect(plot, &TrajectoryPlotWidget::ReorderRequested, this, &TrajectoryView::ReorderPlot);
    connect(plot, &TrajectoryPlotWidget::ClearAllDisplaysRequested, this, &TrajectoryView::ClearAllDisplaysRequested);
    connect(plot, &TrajectoryPlotWidget::ExportSamplesRequested, this, &TrajectoryView::ExportSamplesRequested);
    connect(plot, &TrajectoryPlotWidget::FocusRequested, this, [this](int id) {
        focusedPlotId_ = focusedPlotId_ == id ? -1 : id;
        for (auto* existing : plots_) existing->setVisible(focusedPlotId_ < 0 || existing->PlotId() == focusedPlotId_);
    });
    connect(plot, &TrajectoryPlotWidget::SignalsChanged, this, &TrajectoryView::SignalsChanged);
    connect(plot, &TrajectoryPlotWidget::MergeRequested, this,
            [this](int sourceId, int targetId) {
                QString error;
                if (!MergePlots(sourceId, targetId, error) && !error.isEmpty()) {
                    QMessageBox::information(this, tr("无法合并空间子图"), error);
                }
            });
    splitter_->addWidget(plot);
    splitter_->setStretchFactor(splitter_->indexOf(plot), 1);
    plots_.append(plot);
    emit SignalsChanged();
    UpdateRemoveButtons();
    plot->CaptureData();
    plot->Render();
    return plot;
}

QVector<int> TrajectoryView::SelectedSignalIndices() const {
    QVector<int> indices;
    for (const auto* plot : plots_) {
        if (!plot) continue;
        for (int index : plot->SelectedSignalIndices()) {
            if (!indices.contains(index)) indices.append(index);
        }
    }
    return indices;
}

QVector<QVector<int>> TrajectoryView::SelectedSignalGroups() const {
    QVector<QVector<int>> result;
    for (const auto* plot : plots_) result += plot->SelectedSignalGroups();
    return result;
}

bool TrajectoryView::MergePlots(int sourcePlotId, int targetPlotId, QString& errorMessage) {
    errorMessage.clear();
    if (sourcePlotId == targetPlotId) return false;
    TrajectoryPlotWidget* source = nullptr;
    TrajectoryPlotWidget* target = nullptr;
    for (auto* plot : plots_) {
        if (plot->PlotId() == sourcePlotId) source = plot;
        if (plot->PlotId() == targetPlotId) target = plot;
    }
    if (!source || !target) {
        errorMessage = tr("空间子图不存在或已被删除");
        return false;
    }
    if (source->Dimension() != target->Dimension()) {
        errorMessage = tr("二维与三维子图使用不同坐标系，不能合并");
        return false;
    }
    target->AppendSnapshots(source->Snapshots());
    RemovePlot(sourcePlotId);
    target->CaptureData();
    target->Render();
    return true;
}

void TrajectoryView::RemovePlot(int plotId) {
    focusedPlotId_ = -1;
    for (auto* existing : plots_) existing->show();
    for (int i = 0; i < plots_.size(); ++i) {
        if (plots_[i]->PlotId() != plotId) continue;
        auto* plot = plots_.takeAt(i);
        plot->setParent(nullptr);
        plot->deleteLater();
        break;
    }
    UpdateRemoveButtons();
    emit SignalsChanged();
}

void TrajectoryView::ReorderPlot(int sourcePlotId, int targetPlotId) {
    int source = -1, target = -1;
    for (int i = 0; i < plots_.size(); ++i) {
        if (plots_[i]->PlotId() == sourcePlotId) source = i;
        if (plots_[i]->PlotId() == targetPlotId) target = i;
    }
    if (source < 0 || target < 0 || source == target) return;
    plots_.move(source, target);
    splitter_->insertWidget(target, plots_[target]);
    for (int i = 0; i < plots_.size(); ++i) plots_[i]->SetPlotOrder(i);
}

void TrajectoryView::ClearPlots() {
    const auto old = plots_;
    plots_.clear();
    for (auto* plot : old) {
        plot->setParent(nullptr);
        delete plot;
    }
}

void TrajectoryView::ClearDisplayedPlots() {
    refreshTimer_->stop();
    ClearPlots();
    focusedPlotId_ = -1;
    dirty_ = false;
    UpdateRemoveButtons();
}

void TrajectoryView::UpdateRemoveButtons() {
    const bool hasPlots = !plots_.isEmpty();
    if (emptyState_) emptyState_->setVisible(!hasPlots);
    if (splitter_) splitter_->setVisible(hasPlots);
    for (int i = 0; i < plots_.size(); ++i) {
        plots_[i]->SetPlotOrder(i);
        plots_[i]->SetRemoveEnabled(true);
    }
}

void TrajectoryView::SetTheme(const AppTheme& theme) {
    theme_ = theme;
    for (auto* plot : plots_) plot->SetTheme(theme_);
}

void TrajectoryView::ConfigureSignals(const pat::FormatDefinition& format) {
    format_ = format;
    source_ = nullptr;
    refreshTimer_->stop();
    ClearPlots();
    nextPlotId_ = 0;
    AddPlot(TrajectoryDimension::TwoD);
    dirty_ = true;
}

void TrajectoryView::SetDataSource(const QVector<pat::Series>* series,
                                   pat::TrajectoryPairing pairing) {
    source_ = series;
    pairing_ = pairing;
    for (auto* plot : plots_) plot->SetDataSource(source_, pairing_);
    RequestRefresh();
}

void TrajectoryView::SetTimeWindow(double start, double end) {
    windowStart_ = start;
    windowEnd_ = end;
    for (auto* plot : plots_) plot->SetTimeWindow(start, end);
}

void TrajectoryView::SetTimeCursor(double time) {
    for (auto* plot : plots_) plot->SetTimeCursor(time);
}

void TrajectoryView::ClearTimeCursor() {
    for (auto* plot : plots_) plot->ClearTimeCursor();
}

void TrajectoryView::SetDisplayTransforms(
    const QHash<int, pat::DisplayTransform>& transforms) {
    transforms_ = transforms;
    for (auto* plot : plots_) plot->SetDisplayTransforms(transforms_);
    dirty_ = true;
}

void TrajectoryView::SetPaused(bool paused) {
    paused_ = paused;
    if (paused_) refreshTimer_->stop();
    else if (dirty_) QTimer::singleShot(0, this, &TrajectoryView::RefreshNow);
}

void TrajectoryView::CaptureAllPlots() {
    for (auto* plot : plots_) plot->CaptureData();
}

void TrajectoryView::RequestRefresh() {
    dirty_ = true;
    CaptureAllPlots();
    if (!paused_ && isVisible() && !refreshTimer_->isActive()) refreshTimer_->start();
}

void TrajectoryView::RefreshNow() {
    CaptureAllPlots();
    if (paused_ || !isVisible()) {
        dirty_ = true;
        return;
    }
    refreshTimer_->stop();
    for (auto* plot : plots_) plot->Render();
    dirty_ = false;
}

void TrajectoryView::ResetSession() {
    for (auto* plot : plots_) plot->ResetHistory();
    dirty_ = true;
}

void TrajectoryView::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (dirty_ && !paused_) QTimer::singleShot(0, this, &TrajectoryView::RefreshNow);
}
