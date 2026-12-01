#include "ui/MainWindow.h"
#include "ui/MixedLoadController.h"
#include <QtEndian>
#include "ui/AboutDialog.h"
#include "ui/AppTheme.h"
#include "ui/ChartArea.h"
#include "ui/CompactValueAxis.h"
#include "ui/DisplayGroupManager.h"
#include "ui/SignalChartView.h"
#include "ui/SignalTreeWidget.h"
#include "ui/TrajectoryView.h"
#include "ui/TimeRangeControl.h"
#include "ui/SignalProcessingDialogs.h"
#include <QDialogButtonBox>

#include <QComboBox>
#include <QContextMenuEvent>
#include <QCheckBox>
#include <QPainter>
#include <QCompleter>
#include <QAction>
#include <QApplication>
#include <QDockWidget>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QDataStream>
#include <QFile>
#include <QFileDialog>
#include <QFontMetricsF>
#include <QGraphicsSimpleTextItem>
#include <QGraphicsTextItem>
#include <QGraphicsLineItem>
#include <QLabel>
#include <QLineEdit>
#include <QInputDialog>
#include <QMenuBar>
#include <QMenu>
#include <QMouseEvent>
#include <QMessageBox>
#include <QPushButton>
#include <QProgressDialog>
#include <QScopeGuard>
#include <QSet>
#include <QSettings>
#include <QSplitter>
#include <QSplitterHandle>
#include <QTabWidget>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>
#include <QtCharts/QChart>
#include <QtCharts/QLegend>
#include <QtCharts/QLineSeries>
#include <QtCharts/QScatterSeries>
#include <QtCharts/QValueAxis>
#include <algorithm>
#include <cmath>
#include <QtTest>

#if defined(Q_OS_MACOS)
#include <util.h>
#else
#include <pty.h>
#endif
#include <unistd.h>

namespace {

double RelativeLuminance(const QColor& color) {
    const auto linear = [](double component) {
        return component <= 0.04045 ? component / 12.92
                                    : std::pow((component + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF())
        + 0.0722 * linear(color.blueF());
}

double ContrastRatio(const QColor& first, const QColor& second) {
    const double a = RelativeLuminance(first);
    const double b = RelativeLuminance(second);
    return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

}  // namespace

class UiTests : public QObject {
    Q_OBJECT

private slots:
    void middlePanAndDenseGrid();
    void sidebarCloseAndMeasurement();
    void collapseGroupsAndClearAllDisplays();
    void cursorReadsSamplesWithoutInterpolation();
    void readoutsFollowAllThemes();
    void timeHoverLinksSpatialCursors();
    void trajectoryAxesSettleAfterRangeChanges();
    void firstReleaseUiWorkflow();
    void sharedCursorClearsWithoutTrails();
    void guidePositionInputAndPointerReadouts();
    void visibleRangeExtrema();
    void initTestCase();
    void informationMenuShowsVersionAndBundledChangelog();
    void importVmcMenuOpensSourceDialog();
    void vmcScanReportsErrorsAndTailWarnings_data();
    void vmcScanReportsErrorsAndTailWarnings();
    void openFormatMenuLoadsFile();
    void plotCsvExportReportsSuccessAfterSaving();
    void liveChartsAppearBeforeFirstFrame();
    void mixedSignalLabelsUseGroupContext();
    void mergedCursorLabelsAvoidCollisionsAndKeepLegendCompact_data();
    void mergedCursorLabelsAvoidCollisionsAndKeepLegendCompact();
    void chartGroupsGuidesAndAxes();
    void guideShowsAllCrossingsAndKeepsCursor();
    void liveChartsLimitVisibleWork();
    void axisLabelsDistinguishSmallDeltas();
    void incrementalMergesKeepAllSignals();
    void groupedTreeDragUsesPayload();
    void chartHeaderDropMergesUnlessShift();
    void trajectoryTabPlotsOfflineCoordinates();
    void spatialPlotsKeepHistoryMergeAndApplyTransforms();
    void signalSearchOperatesOnMainSelection();
    void exactFieldSearchComesFirst();
    void displayProcessingWorksWithLiveMergedCharts();
    void differencePickerSearchSwapAndCreate();
    void chartZoomAlignmentFocusAndSharedGuides();
    void trajectoryVisibilityKeepsHistory();
    void themesUpdateControlsAndCharts();
    void indexedLoadingCoalescesAndZooms();
    void timeRangeControlSupportsHandlesAndPanning();
    void spatialRangeUsesTimeAndRestoresHistory();

private:
    QTemporaryDir settingsDirectory_;
};

void UiTests::middlePanAndDenseGrid() {
    const auto drag = [](QWidget* viewport, QPoint start, QPoint end) {
        QTest::mousePress(viewport, Qt::MiddleButton, Qt::NoModifier, start);
        QMouseEvent move(QEvent::MouseMove, end, viewport->mapToGlobal(end), Qt::NoButton, Qt::MiddleButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &move);
        QTest::mouseRelease(viewport, Qt::MiddleButton, Qt::NoModifier, end);
    };
    QVector<pat::Series> source(1);
    source[0].samples = {{0, 0}, {10, 10}};
    SignalChartView view;
    view.Configure("pan", {}, "s", false, {Qt::cyan}, {0}, {source[0].samples}, &source, 0, 10, 0, 10, 0);
    view.resize(800, 360); view.show(); QTest::qWait(30);
    view.SetGuideLines({{GuideOrientation::Horizontal, 5}});
    view.SetDenseGrid(true);
    for (auto* axis : view.chart()->axes()) QCOMPARE(qobject_cast<QValueAxis*>(axis)->minorTickCount(), 0);
    QSignalSpy pan(&view, &SignalChartView::XRangeRequested);
    auto* y = qobject_cast<QValueAxis*>(view.chart()->axes(Qt::Vertical).first());
    QVERIFY(y->tickCount() > 3);
    auto* labeledY = dynamic_cast<CompactValueAxis*>(y);
    QVERIFY(labeledY);
    QCOMPARE(labeledY->categoriesLabels().size(), y->tickCount());
    const int compactCount = y->tickCount();
    view.resize(800, 700); QTest::qWait(50);
    QVERIFY(y->tickCount() > compactCount);
    QCOMPARE(labeledY->categoriesLabels().size(), y->tickCount());
    for (int i = 0; i < y->tickCount(); ++i) {
        const double expected = y->min() + (y->max() - y->min()) * i / (y->tickCount() - 1);
        QVERIFY(std::abs(labeledY->endValue(labeledY->categoriesLabels()[i]) - expected) < 1e-8);
    }
    const double beforeY = y->min();
    const QPoint start = view.mapFromScene(view.chart()->mapToScene(view.chart()->plotArea().center()));
    drag(view.viewport(), start, start + QPoint(40, 20));
    QCOMPARE(pan.count(), 1);
    QVERIFY(pan.first()[0].toDouble() < 0);
    QVERIFY(y->min() > beforeY);
    QCOMPARE(view.GuideLines().size(), 1);
    view.ResetYZoom(); QCOMPARE(y->min(), beforeY);
    view.SetDenseGrid(false);
    QCOMPARE(y->tickCount(), 3);
    for (auto* axis : view.chart()->axes()) QCOMPARE(qobject_cast<QValueAxis*>(axis)->minorTickCount(), 0);

    TrajectoryPlotWidget spatial(0, TrajectoryDimension::TwoD);
    spatial.resize(1100, 600); spatial.show(); QTest::qWait(30);
    auto* chart = spatial.findChild<QChartView*>();
    auto* x = qobject_cast<QValueAxis*>(chart->chart()->axes(Qt::Horizontal).first());
    spatial.SetDenseGrid(true);
    QCOMPARE(x->minorTickCount(), 0);
    QCOMPARE(x->tickCount(), 5);
    auto* spatialY = qobject_cast<QValueAxis*>(chart->chart()->axes(Qt::Vertical).first());
    QVERIFY(spatialY->tickCount() > 5);
    const double beforeX = x->min(), span = x->max() - x->min();
    const QPoint center = chart->mapFromScene(chart->chart()->mapToScene(chart->chart()->plotArea().center()));
    drag(chart->viewport(), center, center + QPoint(30, 20));
    QVERIFY(x->min() < beforeX);
    QVERIFY(std::abs(x->max() - x->min() - span) < 1e-10);
    spatial.SetTheme(ThemeFor(AppThemeId::ForestDark));
    QVERIFY(spatialY->tickCount() > 5);
    spatial.SetDenseGrid(false);
    QCOMPARE(spatialY->tickCount(), 5);
    QCOMPARE(x->tickCount(), 5);
}

void UiTests::sidebarCloseAndMeasurement() {
    QCOMPARE(pat::CoordinateDistance({0, 0}, {3, 4}, false), 5.0);
    QCOMPARE(pat::CoordinateDistance({120, 30}, {120, 30}, true), 0.0);
    QVERIFY(std::abs(pat::CoordinateDistance({0, 0}, {1, 0}, true) - 111195.0802) < 0.01);
    QVERIFY(std::abs(pat::CoordinateDistance({179, 0}, {-179, 0}, true) - 222390.1605) < 0.01);
    QVERIFY(std::abs(pat::CoordinateDistance({0, 0}, {0.017453292519943295, 0}, true, true) - 111195.0802) < 0.01);
    QVERIFY(std::isnan(pat::CoordinateDistance({0, 91}, {1, 0}, true)));
    QVERIFY(std::isnan(pat::CoordinateDistance({181, 0}, {1, 0}, true)));
    MainWindow window;
    window.show();
    auto* pane = window.findChild<QWidget*>("signalPane");
    auto* splitter = window.findChild<QSplitter*>("signalPaneSplitter");
    QVERIFY(splitter);
    auto* toggle = splitter->handle(1)->findChild<QPushButton*>("toggleSignalPane");
    QVERIFY(pane && toggle);
    QTest::qWait(30);
    const int expandedWidth = splitter->sizes().first();
    QVERIFY(expandedWidth > 0);
    QVERIFY(toggle->height() >= 100);
    toggle->click(); QCOMPARE(splitter->sizes().first(), 0);
    QVERIFY(toggle->isVisible());
    toggle->click(); QCOMPARE(splitter->sizes().first(), expandedWidth);

    QVector<pat::Series> source(1);
    source[0].samples = {{0, 1}, {1, 2}};
    SignalChartView signal;
    signal.Configure("test", {}, "s", false, {Qt::cyan}, {0}, {source[0].samples}, &source, 0, 3, 0, 1, 0);
    QSignalSpy closed(&signal, &SignalChartView::HideSignalsRequested);
    auto* close = signal.findChild<QToolButton*>("closeSignalPlot");
    QVERIFY(close);
    signal.resize(800, 350); signal.show(); QTest::qWait(30);
    for (const QSize size : {QSize(800, 350), QSize(1100, 600), QSize(650, 300)}) {
        signal.resize(size); QTest::qWait(30);
        const QRect area = signal.mapFromScene(signal.chart()->mapToScene(signal.chart()->plotArea())).boundingRect();
        QVERIFY(area.contains(close->geometry()));
        QVERIFY(std::abs(area.right() - close->geometry().right() - 4) <= 1);
        QVERIFY(std::abs(close->y() - area.top() - 4) <= 1);
    }
    close->click(); QTRY_COMPARE(closed.count(), 1);
    QCOMPARE(closed.first().first().value<QVector<int>>(), QVector<int>{0});

    QString error;
    QVERIFY(window.formatDocument_.LoadFromFile(QString::fromUtf8(PAT_SOURCE_DIR) + "/samples/cp01_b3_navigation.json", error));
    TrajectoryView view;
    view.ConfigureSignals(window.formatDocument_.Format());
    QVector<pat::Series> data(window.formatDocument_.Format().signalFormats.size());
    for (auto& series : data) series.samples = {{0, 1}, {1, 2}, {2, 3}};
    view.SetDataSource(&data, pat::TrajectoryPairing::SampleIndex);
    view.RefreshNow();
    view.resize(1200, 700); view.show();
    view.SetTheme(ThemeFor(AppThemeId::ForestDark));
    view.setStyleSheet(BuildApplicationStyleSheet(ThemeFor(AppThemeId::ForestDark)));
    auto* plot = view.findChild<TrajectoryPlotWidget*>();
    auto* chart = plot->findChild<QChartView*>();
    auto* mode = plot->findChild<QComboBox*>("trajectoryCoordinateMode");
    auto* measure = plot->findChild<QCheckBox*>("trajectoryMeasure");
    auto* readout = plot->findChild<QLabel*>("trajectoryMeasureReadout");
    QVERIFY(mode && measure && readout);
    plot->SetGeographicMode(); QCOMPARE(mode->currentIndex(), 1);
    measure->setChecked(true);
    QTest::qWait(100);
    auto* line = qobject_cast<QLineSeries*>(chart->chart()->series().first());
    QVERIFY(line && line->count() >= 2);
    const auto pixel = [chart, line](int index) {
        return chart->mapFromScene(chart->chart()->mapToScene(chart->chart()->mapToPosition(line->at(index), line)));
    };
    QTest::mouseClick(chart->viewport(), Qt::LeftButton, Qt::NoModifier, pixel(0));
    QVERIFY(!readout->isHidden());
    QTest::mouseMove(chart->viewport(), pixel(1));
    QVERIFY(readout->text().contains("采样点"));
    QVERIFY(readout->text().contains("球面"));
    QTest::mouseClick(chart->viewport(), Qt::LeftButton, Qt::NoModifier, pixel(1));
    const auto locked = readout->text();
    const auto screenshotDirectory = qEnvironmentVariable("PAT_UI_SCREENSHOT_DIR");
    if (!screenshotDirectory.isEmpty()) QVERIFY(view.grab().save(screenshotDirectory + "/geo-measure.png"));
    QTest::mouseMove(chart->viewport(), pixel(2)); QCOMPARE(readout->text(), locked);
    QTest::mouseClick(chart->viewport(), Qt::RightButton, Qt::NoModifier, pixel(1));
    QVERIFY(readout->isHidden()); QVERIFY(measure->isChecked());
    QTest::mouseClick(chart->viewport(), Qt::LeftButton, Qt::NoModifier, pixel(0));
    QVERIFY(!readout->isHidden());
    mode->setCurrentIndex(0); QVERIFY(readout->isHidden());
    measure->setChecked(false);
    QCOMPARE(chart->rubberBand(), QChartView::RectangleRubberBand);
    const auto count = view.PlotCount();
    view.findChild<QPushButton*>("addTrajectoryGeo")->click();
    QCOMPARE(view.PlotCount(), count + 1);
    for (auto* added : view.findChildren<TrajectoryPlotWidget*>()) {
        if (added != plot) QCOMPARE(added->findChild<QComboBox*>("trajectoryCoordinateMode")->currentIndex(), 1);
    }
}

void UiTests::initTestCase() {
    QVERIFY(settingsDirectory_.isValid());
    // Never inherit stale file-picker directories or change the user's settings.
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDirectory_.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, settingsDirectory_.path());
}

void UiTests::collapseGroupsAndClearAllDisplays() {
    MainWindow window;
    QString error;
    const QString root = QString::fromUtf8(PAT_SOURCE_DIR);
    QVERIFY(window.formatDocument_.LoadFromFile(root + "/samples/cp01_b3_navigation.json", error));
    QVERIFY(window.dataSession_.Load(root + "/samples/cp01_b3_synthetic.hex", window.formatDocument_.Format(), error));
    window.BuildSignalTree();
    for (int i = 0; i < window.signalTree_->topLevelItemCount(); ++i)
        QVERIFY(!window.signalTree_->topLevelItem(i)->isExpanded());
    QVERIFY(!window.findChild<QPushButton*>("expandSignalGroups"));
    QVERIFY(!window.findChild<QPushButton*>("collapseSignalGroups"));
    const auto triggerGroupMenu = [&window](const QString& text) {
        QTimer::singleShot(0, &window, [text] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            QVERIFY(menu);
            bool found = false;
            for (auto* action : menu->actions()) if (action->text() == text) {
                action->trigger(); found = true; break;
            }
            menu->close();
            QVERIFY(found);
        });
        window.ShowSignalActionsMenu({}, false, QPoint(100, 100));
    };
    triggerGroupMenu(QStringLiteral("全部展开信号组"));
    QVERIFY(window.signalTree_->topLevelItem(0)->isExpanded());
    triggerGroupMenu(QStringLiteral("全部折叠信号组"));
    QVERIFY(!window.signalTree_->topLevelItem(0)->isExpanded());
    window.signalTreeController_->SetSignalsChecked({0, 7}, true);
    window.UpdateCharts();
    const auto sampleCount = window.dataSession_.Series().first().samples.size();
    auto* plot = window.chartArea_->findChild<SignalChartView*>();
    QVERIFY(plot);
    emit plot->ClearAllDisplaysRequested();
    QTRY_VERIFY(window.signalTreeController_->CollectCheckedSignalIndices().isEmpty());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCOMPARE(window.chartArea_->findChildren<SignalChartView*>().size(), 0);
    QCOMPARE(window.trajectoryView_->PlotCount(), 0);
    QCOMPARE(window.dataSession_.Series().first().samples.size(), sampleCount);
    window.signalTreeController_->SetSignalsChecked({0}, true); window.UpdateCharts();
    QVERIFY(window.chartArea_->findChild<SignalChartView*>());
    auto* spatial = window.trajectoryView_->AddPlot(TrajectoryDimension::ThreeD);
    emit spatial->ClearAllDisplaysRequested();
    QTRY_COMPARE(window.trajectoryView_->PlotCount(), 0);
    QVERIFY(window.signalTreeController_->CollectCheckedSignalIndices().isEmpty());
}

void UiTests::cursorReadsSamplesWithoutInterpolation() {
    QVector<pat::Series> source(1);
    source[0].name = "discrete";
    source[0].samples = {{0, 0}, {10, 100}};
    const auto original = source[0].samples;
    SignalChartView view;
    view.resize(800, 350);
    view.Configure("discrete", {}, "s", false, {Qt::cyan}, {0}, {original}, &source, -10, 110, 0, 10, 0);
    view.SetRangeContext({0, 10, 0, 10, .01, true});
    view.show(); QTest::qWait(30);
    const auto visibleReading = [&]() -> QString {
        for (auto* item : view.chart()->childItems()) {
            auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
            if (label && label->isVisible() && label->text().startsWith("k:")) return label->text();
        }
        return {};
    };
    view.SetCursorX(4);
    QCOMPARE(visibleReading(), QString("k:0\nv:0.0000"));
    view.SetCursorX(6);
    QCOMPARE(visibleReading(), QString("k:10\nv:100.0000"));
    view.SetCursorX(-1); QVERIFY(visibleReading().isEmpty());
    view.SetCursorX(11); QVERIFY(visibleReading().isEmpty());
    view.SetGuideLines({{GuideOrientation::Vertical, 4}});
    const QPoint hover = view.mapFromScene(view.chart()->mapToScene(
        view.chart()->mapToPosition(QPointF(4, 50))));
    QMouseEvent move(QEvent::MouseMove, QPointF(hover), view.viewport()->mapToGlobal(hover), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &move);
    const auto* popup = view.findChild<QLabel*>("guideHoverPopup");
    QVERIFY(popup->isVisible());
    QVERIFY(popup->text().contains("key=0  val=0"));
    QVERIFY(popup->text().contains("不插值"));
    QCOMPARE(source[0].samples, original);
    QCOMPARE(qobject_cast<QLineSeries*>(view.chart()->series().first())->points(), original);
    // Respect gaps and explicit step/hold operations, without changing them.
    source[0].samples = {{0, 1}, {5, qQNaN()}, {10, 100}};
    view.SetCursorX(4); QVERIFY(visibleReading().isEmpty());
    view.SetCursorX(6); QVERIFY(visibleReading().isEmpty());
    view.SetCursorX(10); QCOMPARE(visibleReading(), QString("k:10\nv:100.0000"));
    source[0].samples = {{0, 1}, {10, 1}, {10, 100}};
    view.SetCursorX(9); QCOMPARE(visibleReading(), QString("k:0\nv:1.0000"));
    view.SetCursorX(10); QCOMPARE(visibleReading(), QString("k:10\nv:100.0000"));
}

void UiTests::readoutsFollowAllThemes() {
    QVector<pat::Series> source(1);
    source[0].samples = {{0, 10}, {1, 20}};
    SignalChartView view;
    view.resize(800, 350);
    view.Configure("theme", {}, "s", false, {Qt::cyan}, {0}, {source[0].samples}, &source, 0, 30, 0, 1, 0);
    view.SetExtremaText({"max:20\nmin:10"});
    view.show(); QTest::qWait(30);
    TrajectoryPlotWidget spatial2D(90, TrajectoryDimension::TwoD);
    TrajectoryPlotWidget spatial3D(91, TrajectoryDimension::ThreeD);
    for (auto id : AvailableThemeIds()) {
        const auto& theme = ThemeFor(id);
        view.SetTheme(theme);
        spatial2D.SetTheme(theme); spatial3D.SetTheme(theme);
        view.SetCursorX(.4);
        QGraphicsSimpleTextItem* reading = nullptr;
        for (auto* item : view.chart()->childItems()) {
            auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
            if (!label || !label->isVisible() || !label->text().startsWith("k:")) continue;
            reading = label;
            QCOMPARE(label->brush().color(), ReadoutTextColor(theme));
            QCOMPARE(label->font().pointSizeF(), 9.0);
            QCOMPARE(label->pen().style(), Qt::NoPen);
        }
        QVERIFY(reading);
        QVERIFY(ContrastRatio(ReadoutTextColor(theme), ReadoutBackgroundColor(theme)) >= 4.5);
        const auto image = view.grab().toImage();
        const auto bounds = reading->boundingRect();
        const QPoint at = view.mapFromScene(reading->mapToScene(QPointF(bounds.right()-2, bounds.center().y())));
        QCOMPARE(image.pixelColor(qRound(at.x()*image.devicePixelRatio()), qRound(at.y()*image.devicePixelRatio())), ReadoutBackgroundColor(theme));
        QCOMPARE(view.findChild<QLabel*>("chartMousePosition")->styleSheet(), BuildReadoutStyleSheet(theme));
        QCOMPARE(view.findChild<QLabel*>("guideHoverPopup")->styleSheet(), BuildReadoutStyleSheet(theme));
        QCOMPARE(spatial2D.findChild<QLabel*>("trajectory2DMousePosition")->styleSheet(), BuildReadoutStyleSheet(theme));
        QCOMPARE(spatial2D.findChild<QLabel*>("trajectoryTimeCursor")->styleSheet(), BuildReadoutStyleSheet(theme));
        QCOMPARE(spatial3D.findChild<QLabel*>("trajectory3DMousePosition")->styleSheet(), BuildReadoutStyleSheet(theme));
        QCOMPARE(spatial3D.findChild<QLabel*>("trajectoryTimeCursor")->styleSheet(), BuildReadoutStyleSheet(theme));
        const QString screenshots = qEnvironmentVariable("PAT_UI_SCREENSHOT_DIR");
        if (!screenshots.isEmpty()) QVERIFY(view.grab().save(screenshots + "/readout-" + theme.key + ".png"));
    }
}

void UiTests::firstReleaseUiWorkflow() {
    MainWindow window;
    window.ApplyTheme(AppThemeId::IndoorDark, false);
    window.resize(1100, 720);
    window.show(); QTest::qWait(100);
    QVERIFY(window.width() <= 1100);
    QVERIFY(window.height() <= 720);
    QVERIFY(window.chartArea_->findChild<QWidget*>("chartEmptyState")->isVisible());
    QVERIFY(window.chartArea_->findChild<QLabel*>("chartEmptyHint")->text().contains("混合日志"));
    QVERIFY(window.chartArea_->findChild<QPushButton*>("emptyOpenFormat"));
    QVERIFY(window.signalSearchResults_->isHidden());
    QVERIFY(window.signalTree_->columnWidth(0) >= 200);
    const QString screenshots = qEnvironmentVariable("PAT_UI_SCREENSHOT_DIR");
    const auto snapshot = [&](const QString& name) {
        if (screenshots.isEmpty()) return;
        QVERIFY(window.grab().save(QDir(screenshots).filePath(name + ".png")));
        qInfo() << name << window.size() << window.minimumSizeHint();
    };
    snapshot("01-empty");
    QString error;
    const QString root = QString::fromUtf8(PAT_SOURCE_DIR);
    QVERIFY2(window.formatDocument_.LoadFromFile(root + "/samples/cp01_b3_navigation.json", error), qPrintable(error));
    QVERIFY2(window.dataSession_.Load(root + "/samples/cp01_b3_synthetic.hex", window.formatDocument_.Format(), error), qPrintable(error));
    window.BuildSignalTree();
    window.signalTreeController_->SetSignalsChecked({0, 7, 8}, true);
    window.UpdateCharts(); QTest::qWait(100);
    window.UpdateStatus(tr("示例数据已加载；勾选信号开始分析"));
    QCOMPARE(window.chartArea_->findChildren<SignalChartView*>().size(), 3);
    QVERIFY(window.chartArea_->findChild<QWidget*>("chartEmptyState")->isHidden());
    for (auto* chart : window.chartArea_->findChildren<SignalChartView*>())
        QCOMPARE(chart->backgroundBrush().color(), ThemeFor(AppThemeId::IndoorDark).canvasBackground);
    snapshot("02-time-series");
    window.dataViewTabs_->setCurrentIndex(1);
    window.trajectoryView_->RefreshNow(); QTest::qWait(100);
    snapshot("03-trajectories");
    window.dataViewTabs_->setCurrentIndex(0);
    window.resize(1366, 768); QTest::qWait(50);
    snapshot("04-wide");
}

void UiTests::mixedSignalLabelsUseGroupContext() {
    MainWindow window;
    QString error;
    QVERIFY2(window.formatDocument_.LoadFromJsonText(QStringLiteral(R"({
      "schema_version":3,
      "template_id":"mixed_labels",
      "storage":{
        "kind":"indexed_stream_chunks",
        "version":1,
        "layout_sha256":"0000000000000000000000000000000000000000000000000000000000000000",
        "data_file":"mixed.patbin"
      },
      "timestamp":{"value_type":"uint64","unit":"s","scale":0.000000001},
      "streams":[{
        "stream_id":231,
        "source_message_id":"0X00E7",
        "name":"ah_nav",
        "payload_length":8,
        "endianness":"big",
        "signals":[
          {"name":"cur_pos_x","byte_offset":0,"value_type":"float32",
           "group":"AH_NAV [0X00E7]","unit":"m"},
          {"name":"cur_pos_y","byte_offset":4,"value_type":"float32",
           "group":"AH_NAV [0X00E7]","unit":"m"}
        ]
      }]
    })"), error), qPrintable(error));
    window.BuildSignalTree();

    const auto& format = window.formatDocument_.Format();
    QCOMPARE(format.signalFormats[0].name, QStringLiteral("ah_nav.cur_pos_x"));
    QCOMPARE(format.signalFormats[0].DisplayName(), QStringLiteral("cur_pos_x"));
    auto* groupItem = window.signalTree_->topLevelItem(0);
    QVERIFY(groupItem);
    auto* signalItem = groupItem->child(0);
    QVERIFY(signalItem);
    QCOMPARE(signalItem->text(0), QStringLiteral("cur_pos_x"));

    DisplayGroupManager manager;
    manager.UpdateGroups({0}, format);
    QCOMPARE(manager.Groups().size(), 1);
    const QString expectedTitle = QStringLiteral("AH_NAV [0X00E7] - cur_pos_x");
    QCOMPARE(manager.Groups().first().title, expectedTitle);

    QVector<pat::Series> source(1);
    source[0].name = expectedTitle;
    source[0].unit = QStringLiteral("m");
    source[0].samples = {{0.0, 1.0}, {1.0, 2.0}};
    SignalChartView view;
    view.resize(900, 300);
    view.Configure(expectedTitle, source[0].unit, QStringLiteral("s"), false,
                   {QColor(Qt::cyan)}, {0}, {source[0].samples}, &source,
                   0.0, 3.0, 0.0, 1.0, 0);
    view.show();
    QTest::qWait(50);

    QGraphicsSimpleTextItem* titleItem = nullptr;
    for (auto* item : view.chart()->scene()->items()) {
        auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
        if (label && label->text() == QStringLiteral("⠿ ") + expectedTitle) {
            titleItem = label;
            break;
        }
    }
    QVERIFY(titleItem);
    const QRectF plotArea = view.chart()->plotArea();
    QVERIFY(qAbs(titleItem->pos().x() - (plotArea.left() + 4.0)) < 0.5);
    QVERIFY(qAbs(titleItem->pos().y() - (plotArea.top() + 2.0)) < 0.5);
}

void UiTests::mergedCursorLabelsAvoidCollisionsAndKeepLegendCompact_data() {
    QTest::addColumn<int>("signalCount");
    QTest::addColumn<double>("slope");
    QTest::newRow("two") << 2 << 0.0;
    QTest::newRow("two-sloped") << 2 << 3.0;
    QTest::newRow("three") << 3 << 0.0;
    QTest::newRow("six") << 6 << 0.0;
}

void UiTests::mergedCursorLabelsAvoidCollisionsAndKeepLegendCompact() {
    QFETCH(int, signalCount);
    QFETCH(double, slope);
    QVector<pat::Series> source(signalCount);
    const QString group = QStringLiteral("超长混合数据分组 [0X00E7]");
    for (int i = 0; i < source.size(); ++i) {
        source[i].name = QStringLiteral("%1 - signal_%2").arg(group).arg(i + 1);
        source[i].unit = QStringLiteral("m/s");
        const double value = 5.0 + i * 0.002;
        source[i].samples = {{0.0, value - slope / 2}, {0.5, value}, {1.0, value + slope / 2}};
    }

    SignalChartView view;
    view.resize(760, 260);
    const QVector<QColor> colors = {QColor("#5ac8ff"), QColor("#ff8c00"),
                                    QColor("#78dc78")};
    QVector<int> indices;
    QVector<QVector<QPointF>> samples;
    QVector<const pat::Series*> sources;
    for (int i = 0; i < source.size(); ++i) {
        indices.append(i);
        samples.append(source[i].samples);
        sources.append(&source[i]);
    }
    view.Configure(QStringLiteral("合并信号"), QStringLiteral("m/s"), QStringLiteral("s"), true,
                   colors, indices, samples, &source,
                   0.0, 10.0, 0.0, 1.0, 0);
    view.SetDisplaySources(sources, {});
    view.show();
    QTest::qWait(50);
    view.SetCursorX(0.5);

    QVector<QRectF> valueRects;
    QSet<QRgb> labelColors;
    for (auto* item : view.chart()->scene()->items()) {
        auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
        if (!label || !label->isVisible() || !label->text().startsWith(QStringLiteral("k:"))) {
            continue;
        }
        QVERIFY(!label->text().contains(QLatin1Char('\n')));
        QCOMPARE(label->pen().style(), Qt::NoPen);
        valueRects.append(label->sceneBoundingRect());
        labelColors.insert(label->brush().color().rgb());
    }
    QCOMPARE(valueRects.size(), signalCount);
    if (signalCount == 2) {
        auto* chart = view.chart();
        if (slope == 0.0) {
            const qreal sampleY = chart->mapToScene(chart->mapToPosition({0.5, 5.0})).y();
            const qreal stackCenter = (valueRects[0].center().y() + valueRects[1].center().y()) / 2;
            QVERIFY(qAbs(stackCenter - sampleY) < 3);
        }
        for (const auto& rect : valueRects) {
            const double left = chart->mapToValue(chart->mapFromScene(rect.topLeft())).x();
            const double right = chart->mapToValue(chart->mapFromScene(rect.topRight())).x();
            const qreal bottomTrace = chart->mapToScene(
                chart->mapToPosition({left, 5.0 + slope * (left - 0.5)})).y();
            const qreal topTrace = chart->mapToScene(
                chart->mapToPosition({right, 5.002 + slope * (right - 0.5)})).y();
            QVERIFY2(rect.bottom() <= topTrace - 4.5 || rect.top() >= bottomTrace + 4.5,
                     "merged cursor labels must leave clearance around the traces");
        }
    }
    QCOMPARE(labelColors, QSet<QRgb>{QColor("#ffff00").rgb()});
    for (int i = 0; i < valueRects.size(); ++i) {
        for (int j = i + 1; j < valueRects.size(); ++j) {
            QVERIFY2(!valueRects[i].intersects(valueRects[j]),
                     "merged cursor value labels must not overlap");
        }
    }

    for (auto* plotted : view.chart()->series()) {
        QVERIFY(!plotted->name().contains(group));
        QVERIFY(plotted->name().startsWith(QStringLiteral("signal_")));
    }
    QGraphicsItem* legend = nullptr;
    for (auto* item : view.chart()->childItems()) {
        if (item->data(0).toString() == QStringLiteral("signalLegend")) legend = item;
    }
    QVERIFY(legend);
    QVERIFY(legend->isVisible());
    const qreal expectedMaxWidth = std::max(
        72.0, std::min<qreal>(240.0, view.chart()->plotArea().width() * 0.3));
    QVERIFY(legend->boundingRect().width() <= expectedMaxWidth + 1.0);
    QVector<QRectF> rows;
    for (auto* item : legend->childItems()) {
        if (!item->isVisible() || item->data(0).toString() != QStringLiteral("legendLabel")) continue;
        const auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
        QVERIFY(label);
        QVERIFY(!label->text().contains(QChar(0x2026)));
        rows.append(item->mapRectToParent(item->boundingRect()));
        QVERIFY(legend->boundingRect().contains(rows.last()));
    }
    QCOMPARE(rows.size(), source.size());
    std::sort(rows.begin(), rows.end(), [](const QRectF& a, const QRectF& b) {
        return a.top() < b.top();
    });
    for (int i = 1; i < rows.size(); ++i) QVERIFY(rows[i].top() > rows[i - 1].bottom());
    const qreal topPadding = rows.first().top() - legend->boundingRect().top();
    const qreal bottomPadding = legend->boundingRect().bottom() - rows.last().bottom();
    QVERIFY(qAbs(topPadding - bottomPadding) < 1.0);
    view.HideCursor();
    const auto legendPosition = legend->pos();
    const QPoint start = view.mapFromScene(legend->sceneBoundingRect().center());
    const QPoint end = start + QPoint(-100, 35);
    QTest::mousePress(view.viewport(), Qt::LeftButton, Qt::NoModifier, start);
    QMouseEvent moveLegend(QEvent::MouseMove, QPointF(end), QPointF(view.viewport()->mapToGlobal(end)),
                           Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &moveLegend);
    QTest::mouseRelease(view.viewport(), Qt::LeftButton, Qt::NoModifier, end);
    QVERIFY((legend->pos() - legendPosition).manhattanLength() > 30);
    const auto movedLegend = legend->pos();
    view.SetDisplaySources(sources, {});
    QCOMPARE(legend->pos(), movedLegend);
    bool resetLegend = false;
    QTimer::singleShot(0, [&resetLegend] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) return;
        for (auto* action : menu->actions())
            if (action->text() == QStringLiteral("还原信息块位置")) { action->trigger(); resetLegend = true; break; }
        menu->close();
    });
    QContextMenuEvent resetContext(QContextMenuEvent::Mouse, QPoint(60, 60), view.viewport()->mapToGlobal(QPoint(60, 60)));
    QApplication::sendEvent(view.viewport(), &resetContext);
    QVERIFY(resetLegend);
    QCOMPARE(legend->pos(), legendPosition);
}

void UiTests::importVmcMenuOpensSourceDialog() {
    MainWindow window;
    window.show();
    auto* action = window.findChild<QAction*>(QStringLiteral("importVmcLogAction"));
    QVERIFY(action);
    QVERIFY(action->isEnabled());

    bool dialogObserved = false;
    QTimer::singleShot(0, &window, [&]() {
        auto* dialog = window.findChild<QFileDialog*>(QStringLiteral("vmcSourceDialog"));
        if (!dialog) return;
        dialogObserved = dialog->isVisible()
            && !dialog->testOption(QFileDialog::DontUseNativeDialog)
            && dialog->fileMode() == QFileDialog::ExistingFiles;
        dialog->reject();
    });
    action->trigger();
    QVERIFY(dialogObserved);
}

void UiTests::vmcScanReportsErrorsAndTailWarnings_data() {
    QTest::addColumn<int>("kind");
    QTest::newRow("invalid-file-is-not-user-cancellation") << 0;
    QTest::newRow("normal-file-confirms") << 1;
    QTest::newRow("partial-tail-warning-before-conversion") << 2;
    QTest::newRow("user-cancel-remains-cancel") << 3;
}

void UiTests::vmcScanReportsErrorsAndTailWarnings() {
    QFETCH(int, kind);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QByteArray bytes(84, '\0');
    bytes.append(QByteArray::fromHex("a5012301"));
    QByteArray topic(16, '\0'); topic.replace(0, 6, "sensor");
    bytes.append(topic);
    const QByteArray fields("value@u8");
    bytes.append(char(0)); bytes.append(char(fields.size())); bytes.append(fields);
    bytes.append(QByteArray::fromHex("5a01230100000000000003e80107"));
    if (kind == 3) bytes.append(QByteArray::fromHex("5a01230100000000000003e80107").repeated(2000000));
    if (kind == 2) {
        bytes.append(QByteArray::fromHex("5a01230100000121f148ffffff"));
        bytes.append(QByteArray(53, char(0xFF)));
    }
    if (kind == 0) bytes = "invalid";
    const QString path = dir.filePath("source.bin");
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), qint64(bytes.size())); file.close();

    MainWindow window;
    window.show();
    bool selected = false, confirmed = false, timedOut = false, cancelled = false;
    QString errorText, warningText;
    QString phase = QStringLiteral("等待文件选择器");
    QTimer dialogs;
    connect(&dialogs, &QTimer::timeout, &window, [&] {
        if (auto* picker = window.findChild<QFileDialog*>("vmcSourceDialog")) {
            if (picker->isVisible()) {
                if (!selected) picker->setDirectory(dir.path());
                selected = true;
                phase = QStringLiteral("等待文件模型加载并接受源文件");
                // QFileSystemModel loads asynchronously. An early accept() can
                // be ignored; retry while the picker remains open.
                picker->selectFile(path);
                QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
                return;
            }
        }
        phase = QStringLiteral("等待扫描结果或错误提示");
        if (kind == 3 && !cancelled) {
            if (auto* progress = window.findChild<QProgressDialog*>("vmcScanProgress")) {
                if (progress->isVisible()) {
                    cancelled = true;
                    progress->close(); // Simulate the user's close-window action.
                    return;
                }
            }
        }
        for (auto* message : window.findChildren<QMessageBox*>()) {
            if (message->isVisible()) {
                errorText = message->text();
                message->accept();
                return;
            }
        }
        if (auto* inspection = window.findChild<QDialog*>("vmcInspectionDialog")) {
            if (inspection->isVisible()) {
                confirmed = true;
                if (auto* warning = inspection->findChild<QLabel*>("vmcTailWarning"))
                    warningText = warning->text();
                inspection->reject(); // Read-only test: never choose output files.
            }
        }
    });
    QTimer timeout;
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, &window, [&] {
        timedOut = true;
        for (auto* dialog : window.findChildren<QDialog*>()) dialog->reject();
    });
    dialogs.start(10);
    timeout.start(5000);
    window.ImportVmcLog();
    dialogs.stop(); timeout.stop();
    QVERIFY2(!timedOut, qPrintable(phase));
    QVERIFY(selected);
    if (kind == 3) {
        QVERIFY(cancelled);
        QVERIFY(!confirmed);
        QVERIFY(errorText.isEmpty());
        QVERIFY(window.statusLabel_->text().contains(QStringLiteral("扫描已取消")));
        return;
    }
    QVERIFY(!window.statusLabel_->text().contains(QStringLiteral("扫描已取消")));
    if (kind == 0) {
        QVERIFY2(errorText.contains(QStringLiteral("日志过短")), qPrintable(errorText));
        QVERIFY(!confirmed);
    } else {
        QVERIFY2(errorText.isEmpty(), qPrintable(errorText));
        QVERIFY(confirmed);
        if (kind == 2) {
            QVERIFY(warningText.contains(QStringLiteral("不完整记录 1 条")));
            QVERIFY(warningText.contains(QStringLiteral("66 字节")));
            QVERIFY(warningText.contains(QStringLiteral("偏移 0x")));
        } else QVERIFY(warningText.isEmpty());
    }
    QVERIFY(!QFileInfo::exists(dir.filePath("source.patbin")));
}

void UiTests::indexedLoadingCoalescesAndZooms() {
    QTemporaryDir dir;
    QFile file(dir.filePath("large.bin"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QByteArray bytes(800000, '\0');
    for (int i = 0; i < 100000; ++i) {
        qToLittleEndian<quint32>(quint32(i), bytes.data()+i*8);
        qToLittleEndian<quint32>(quint32(i*2), bytes.data()+i*8+4);
    }
    file.write(bytes); file.close();
    MainWindow window;
    QString error;
    QVERIFY2(window.formatDocument_.LoadFromJsonText(QStringLiteral(R"({"record_size":8,"signals":[
        {"name":"x","byte_offset":0,"value_type":"uint32"},
        {"name":"y","byte_offset":4,"value_type":"uint32"}]})"), error), qPrintable(error));
    QVERIFY2(window.mixedDataSession_.Open(file.fileName(), window.formatDocument_.Format(), error), qPrintable(error));
    window.mixedMode_ = true;
    window.BuildSignalTree();
    window.signalTreeController_->SetSignalsChecked({0}, true);
    window.UpdateCharts();
    QTRY_COMPARE_WITH_TIMEOUT(window.mixedDataSession_.Series()[0].samples.size(), 100000, 10000);
    auto charts = window.chartArea_->findChildren<SignalChartView*>();
    QVERIFY(!charts.isEmpty());
    SignalChartView* original = charts.last();
    QVERIFY(QMetaObject::invokeMethod(window.chartArea_, "HandleXRangeRequested", Qt::DirectConnection,
        Q_ARG(double,100.0), Q_ARG(double,110.0)));
    QVERIFY(QMetaObject::invokeMethod(window.chartArea_, "HandleXRangeRequested", Qt::DirectConnection,
        Q_ARG(double,200.0), Q_ARG(double,205.0)));
    QTRY_COMPARE_WITH_TIMEOUT(window.mixedDataSession_.Series()[0].samples.size(), 6, 10000);
    QCOMPARE(window.mixedDataSession_.Series()[0].samples.first(), QPointF(200,200));
    QVERIFY(window.chartArea_->findChildren<SignalChartView*>().contains(original));
    QCOMPARE(window.mixedDataSession_.Statistics().maxX, 99999.0);
    QVERIFY(window.timeRangeControl_->isEnabled());
    auto* rangeStart = window.timeRangeControl_->findChild<QDoubleSpinBox*>("timeRangeStart");
    auto* rangeEnd = window.timeRangeControl_->findChild<QDoubleSpinBox*>("timeRangeEnd");
    QVERIFY(rangeStart && rangeEnd);
    QCOMPARE(rangeStart->value(), 200.0);
    QCOMPARE(rangeEnd->value(), 205.0);
    QVERIFY(window.CreateDifference(0,1,error));
    QTRY_COMPARE_WITH_TIMEOUT(window.seriesProcessing_.DerivedSeries()[0].samples.size(), 6, 10000);
    QCOMPARE(window.seriesProcessing_.DerivedSeries()[0].samples.first(), QPointF(200,-200));
    const auto chartsBeforeTab = window.chartArea_->findChildren<SignalChartView*>();
    window.dataViewTabs_->setCurrentIndex(1);
    QTRY_VERIFY_WITH_TIMEOUT(!window.mixedLoader_->Busy(), 10000);
    auto plots = window.trajectoryView_->findChildren<TrajectoryPlotWidget*>();
    QVERIFY(!plots.isEmpty());
    QCOMPARE(plots.first()->HistoryPointCount(), 6);
    // Changing the shared control on the spatial tab must reload only that interval.
    rangeStart->setValue(201);
    QVERIFY(QMetaObject::invokeMethod(rangeStart, "editingFinished", Qt::DirectConnection));
    QTRY_VERIFY_WITH_TIMEOUT(!window.mixedLoader_->Busy(), 10000);
    QCOMPARE(plots.first()->HistoryPointCount(), 5);
    QCOMPARE(window.mixedDataSession_.Series()[0].samples.first().x(), 201.0);
    QCOMPARE(window.mixedDataSession_.Series()[0].samples.last().x(), 205.0);
    const auto history = plots.first()->HistoryPointCount();
    window.dataViewTabs_->setCurrentIndex(0);
    QTRY_VERIFY_WITH_TIMEOUT(!window.mixedLoader_->Busy(), 10000);
    window.trajectoryView_->RefreshNow();
    QCOMPARE(plots.first()->HistoryPointCount(), history);
    QCOMPARE(window.chartArea_->findChildren<SignalChartView*>(), chartsBeforeTab);

    MixedLoadController loader;
    int completed = 0;
    connect(&loader, &MixedLoadController::Loaded, &window, [&](const pat::MixedDataSession&) { ++completed; });
    loader.Request(window.mixedDataSession_, {0}, {});
    loader.Reset();
    QTest::qWait(150);
    QCOMPARE(completed, 0);
}

void UiTests::themesUpdateControlsAndCharts() {
    QCOMPARE(AvailableThemeIds().size(), 4);
    QCOMPARE(ThemeIdFromKey(QStringLiteral("unknown")), AppThemeId::IndoorDark);
    for (AppThemeId id : AvailableThemeIds()) {
        const auto& theme = ThemeFor(id);
        QVERIFY(ContrastRatio(theme.text, theme.windowBackground) >= 7.0);
        QCOMPARE(theme.seriesColors.size(), 8);
        for (const auto& color : theme.seriesColors) {
            QVERIFY(ContrastRatio(color, theme.plotBackgroundEven) >= 4.0);
            QVERIFY(ContrastRatio(color, theme.plotBackgroundOdd) >= 4.0);
        }
    }

    QSettings settings(QStringLiteral("PAT"), QStringLiteral("PAT"));
    const bool hadStoredTheme = settings.contains(QStringLiteral("appearance/theme"));
    const QVariant storedTheme = settings.value(QStringLiteral("appearance/theme"));
    const auto restoreSettings = qScopeGuard([&settings, hadStoredTheme, storedTheme]() {
        if (hadStoredTheme) settings.setValue(QStringLiteral("appearance/theme"), storedTheme);
        else settings.remove(QStringLiteral("appearance/theme"));
        settings.sync();
    });
    Q_UNUSED(restoreSettings)

    MainWindow window;
    QString error;
    const QString root = QString::fromUtf8(PAT_SOURCE_DIR);
    QVERIFY2(window.formatDocument_.LoadFromFile(
                 root + QStringLiteral("/samples/cp01_b3_navigation.json"), error),
             qPrintable(error));
    window.BuildSignalTree();
    QVERIFY2(window.dataSession_.Load(root + QStringLiteral("/samples/cp01_b3_synthetic.hex"),
                                     window.formatDocument_.Format(), error), qPrintable(error));
    window.signalTreeController_->SetSignalsChecked({0}, true);
    window.UpdateCharts();
    window.show();

    window.ApplyTheme(AppThemeId::OutdoorHighContrast, false);
    const auto& outdoor = ThemeFor(AppThemeId::OutdoorHighContrast);
    QCOMPARE(window.currentThemeId_, AppThemeId::OutdoorHighContrast);
    auto* outdoorAction = window.findChild<QAction*>(
        QStringLiteral("themeAction_outdoor_high_contrast"));
    QVERIFY(outdoorAction);
    QVERIFY(outdoorAction->isChecked());
    QVERIFY(window.styleSheet().contains(outdoor.windowBackground.name()));
    QVERIFY(window.styleSheet().contains(QStringLiteral("QToolButton")));
    window.ApplyTheme(AppThemeId::OutdoorHighContrast, true);
    settings.sync();
    QCOMPARE(settings.value(QStringLiteral("appearance/theme")).toString(),
             ThemeKey(AppThemeId::OutdoorHighContrast));
    MainWindow restoredWindow;
    QCOMPARE(restoredWindow.currentThemeId_, AppThemeId::OutdoorHighContrast);

    auto views = window.chartArea_->findChildren<SignalChartView*>();
    QCOMPARE(views.size(), 1);
    QCOMPARE(views.first()->chart()->backgroundBrush().color(), outdoor.chartBackgroundEven);
    auto* line = qobject_cast<QLineSeries*>(views.first()->chart()->series().first());
    QVERIFY(line);
    QCOMPARE(line->pen().color(), outdoor.seriesColors.first());
    QCOMPARE(line->pen().widthF(), outdoor.seriesLineWidth);
    auto* yAxis = qobject_cast<QValueAxis*>(views.first()->chart()->axes(Qt::Vertical).first());
    QVERIFY(yAxis);
    QCOMPARE(yAxis->labelsColor(), outdoor.axisText);

    auto* trajectoryChart = window.findChild<QChartView*>(QStringLiteral("trajectoryChart"));
    QVERIFY(trajectoryChart);
    QCOMPARE(trajectoryChart->chart()->plotAreaBackgroundBrush().color(),
             outdoor.plotBackgroundEven);

    window.ApplyTheme(AppThemeId::IndoorLight, false);
    const auto& indoorLight = ThemeFor(AppThemeId::IndoorLight);
    views = window.chartArea_->findChildren<SignalChartView*>();
    QCOMPARE(views.size(), 1);
    QCOMPARE(views.first()->chart()->backgroundBrush().color(),
             indoorLight.chartBackgroundEven);
    auto* lightAction = window.findChild<QAction*>(QStringLiteral("themeAction_indoor_light"));
    QVERIFY(lightAction);
    QVERIFY(lightAction->isChecked());
}

void UiTests::differencePickerSearchSwapAndCreate() {
    MainWindow window;
    QString error;
    QVERIFY2(window.formatDocument_.LoadFromFile(QString::fromUtf8(PAT_SOURCE_DIR)
        + QStringLiteral("/samples/cp01_b3_navigation.json"), error), qPrintable(error));
    window.BuildSignalTree();
    DifferenceDialog dialog(window.formatDocument_.Format(), 0, 1);
    auto* left = dialog.findChild<QComboBox*>("differenceLeftCombo");
    auto* right = dialog.findChild<QComboBox*>("differenceRightCombo");
    auto* search = dialog.findChild<QLineEdit*>("differenceASearch");
    auto* swap = dialog.findChild<QPushButton*>("differenceSwapButton");
    auto* ok = dialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
    QVERIFY(left && right && search && swap && ok);
    QVERIFY(ok->isEnabled());
    QVERIFY(dialog.HoldPrevious());
    auto* alignment = dialog.findChild<QComboBox*>("differenceAlignmentCombo");
    QVERIFY(alignment);
    auto* operation = dialog.findChild<QComboBox*>("derivedOperationCombo");
    QVERIFY(operation);
    dialog.show();
    QCoreApplication::processEvents();
    for (auto* combo : {alignment, operation, left, right}) {
        for (int i = 0; i < combo->count(); ++i)
            QVERIFY(combo->width() >= combo->fontMetrics().horizontalAdvance(combo->itemText(i)) + 24);
    }
    operation->setCurrentIndex(operation->findData(int(pat::SeriesOperation::Multiply)));
    QVERIFY(dialog.SparseTimeline());
    QCOMPARE(dialog.Operation(), pat::SeriesOperation::Multiply);
    operation->setCurrentIndex(operation->findData(int(pat::SeriesOperation::Divide)));
    QVERIFY(dialog.SparseTimeline());
    QCOMPARE(dialog.Operation(), pat::SeriesOperation::Divide);
    operation->setCurrentIndex(operation->findData(int(pat::SeriesOperation::Difference)));
    alignment->setCurrentIndex(2);
    QVERIFY(!dialog.Interpolate());
    QVERIFY(!dialog.HoldPrevious());
    alignment->setCurrentIndex(1);
    QVERIFY(dialog.Interpolate());
    alignment->setCurrentIndex(0);
    search->setText(QStringLiteral("不存在的信号_xyz"));
    QCOMPARE(dialog.LeftSignal(), -1);
    QVERIFY(!ok->isEnabled());
    search->clear();
    left->setCurrentIndex(left->findData(0));
    right->setCurrentIndex(right->findData(0));
    QVERIFY(!ok->isEnabled());
    right->setCurrentIndex(right->findData(1));
    search->setText(left->currentText());
    QCOMPARE(left->count(), 1);
    swap->click();
    QCOMPARE(dialog.LeftSignal(), 1);
    QCOMPARE(dialog.RightSignal(), 0);
    QVERIFY(ok->isEnabled());
    const auto& fields = window.formatDocument_.Format().signalFormats;
    for (int i = 0; i < static_cast<int>(fields.size()); ++i) {
        if (fields[i].unit != fields[1].unit) {
            right->setCurrentIndex(right->findData(i));
            QVERIFY(!ok->isEnabled());
            break;
        }
    }

    window.dataViewTabs_->setCurrentWidget(window.trajectoryView_);
    bool opened = false;
    QTimer::singleShot(0, &window, [&] {
        auto* picker = qobject_cast<DifferenceDialog*>(QApplication::activeModalWidget());
        if (!picker) { if (auto* modal = qobject_cast<QDialog*>(QApplication::activeModalWidget())) modal->reject(); return; }
        opened = true;
        picker->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
    });
    auto* button = window.findChild<QPushButton*>("createDifferenceButton");
    QVERIFY(button);
    QVERIFY(window.findChild<QAction*>("createDifferenceAction"));
    button->click();
    QVERIFY(opened);
    QCOMPARE(window.seriesProcessing_.DerivedDefinitions().size(), 1);
    QCOMPARE(window.seriesProcessing_.DerivedDefinitions().first().operation, pat::SeriesOperation::Difference);
    QVERIFY(window.seriesProcessing_.DerivedDefinitions().first().holdPrevious);
    QCOMPARE(window.dataViewTabs_->currentWidget(), window.chartArea_);

    DifferenceDialog chainDialog(window.formatDocument_.Format(), -1, 0, nullptr,
                                 window.seriesProcessing_.DerivedDefinitions());
    QCOMPARE(chainDialog.LeftSignal(), -1);
    auto* coefficient = chainDialog.findChild<QDoubleSpinBox*>("operandAScale");
    auto* offset = chainDialog.findChild<QDoubleSpinBox*>("operandAOffset");
    QVERIFY(coefficient && offset);
    coefficient->setValue(2); offset->setValue(10);
    QCOMPARE(chainDialog.LeftTransform().scale, 2.0);
    QCOMPARE(chainDialog.LeftTransform().offset, 10.0);
    QVERIFY(chainDialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->isEnabled());
    QVERIFY(window.CreateDerived(-1, 0, pat::SeriesOperation::Sum, error, false, true, {2,10}));
    window.HandleHideSignalsRequested({-1});
    QCOMPARE(window.seriesProcessing_.DerivedDefinitions().size(), 2);
    QVERIFY(!window.seriesProcessing_.DerivedDefinitions()[0].visible);
    QCOMPARE(window.seriesProcessing_.DerivedDefinitions()[1].leftSignal, -1);

    SignalChartView view;
    QVector<pat::Series> source(1);
    view.Configure("difference", {}, "s", false, {Qt::cyan}, {-1}, {{}}, &source, -1, 1, 0, 1, 0);
    view.SetSeriesSamples({{}});
    QGraphicsSimpleTextItem* hint = nullptr;
    for (auto* item : view.chart()->childItems()) {
        auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
        if (label && label->text().contains(QStringLiteral("无有效运算值"))) hint = label;
    }
    QVERIFY(hint && hint->isVisible());
    view.SetSeriesSamples({{{0.5, 0.2}}});
    QVERIFY(!hint->isVisible());
    QVERIFY(qobject_cast<QLineSeries*>(view.chart()->series().first())->pointsVisible());

    source[0].samples = {{0, qQNaN()}, {1, 2}, {2, 3}, {3, qQNaN()}, {4, 5}, {5, 6}};
    view.SetDisplaySources({&source[0]}, {});
    view.SetSeriesSamples({source[0].samples});
    QCOMPARE(view.chart()->series().size(), 2);
    for (int sweep = 0; sweep < 3; ++sweep) {
        for (double x : {0.0, 1.0, 2.0, 3.0, 4.0, 5.0}) {
            view.SetCursorX(x);
            if (x == 1.0 || x == 4.0) {
                bool sawValue = false;
                for (auto* item : view.chart()->childItems()) {
                    auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
                    if (label && label->isVisible() && label->text().contains("v:")) sawValue = true;
                }
                QVERIFY(sawValue);
            }
            for (auto* series : view.chart()->series()) {
                auto* line = qobject_cast<QLineSeries*>(series);
                QCOMPARE(line->count(), 2);
                for (const auto& p : line->points()) QVERIFY(std::isfinite(p.y()));
            }
        }
        view.HideCursor();
    }
    ChartArea area;
    pat::SeriesStatistics stats;
    stats.maxX = 5; stats.minStep = .01; stats.hasRange = true;
    area.SetSeries(&source);
    area.SetDerivedSeries(&source);
    area.SetStatistics(stats);
    area.SetDisplayGroups({{{-1}, "difference", {}, false}});
    area.RefreshCharts();
    area.resize(800, 400); area.show(); QTest::qWait(30);
    auto* derivedView = area.findChild<SignalChartView*>();
    QVERIFY(derivedView);
    auto* axis = qobject_cast<QValueAxis*>(derivedView->chart()->axes(Qt::Vertical).first());
    QVERIFY(std::isfinite(axis->min()) && std::isfinite(axis->max()));
    QVERIFY(axis->min() <= 2 && axis->max() >= 6);
    source[0].samples = {{0, 1}, {1, 1}, {1, 4}, {2, 4}};
    derivedView->SetCursorX(1);
    bool sawUpdatedStep = false;
    for (auto* item : derivedView->chart()->childItems()) {
        auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
        if (label && label->isVisible() && label->text().contains("v:4.0000")) sawUpdatedStep = true;
    }
    QVERIFY(sawUpdatedStep);
}

void UiTests::chartZoomAlignmentFocusAndSharedGuides() {
    QVector<pat::Series> source(3);
    source[0].samples = {{0, 10}, {1, 20}, {2, 15}};
    source[1].samples = {{0, 1e12}, {1, 1e12 + .01}, {2, 1e12 + .005}};
    source[2].samples = {{0, -1e20}, {1, 1e20}, {2, 0}};
    ChartArea area;
    area.resize(1000, 800);
    area.SetSeries(&source);
    area.SetDisplayGroups({{{0}, "A", "m", false}, {{1}, "B", QString(100, 'u'), false}, {{2}, "C", "rad/s", false}});
    pat::SeriesStatistics stats; stats.maxX = 2; stats.minStep = .001; stats.hasRange = true;
    area.SetStatistics(stats); area.RefreshCharts(); area.show(); QTest::qWait(50);
    const auto charts = area.findChildren<SignalChartView*>();
    QCOMPARE(charts.size(), 3);
    auto inScreenOrder = charts;
    std::sort(inScreenOrder.begin(), inScreenOrder.end(), [](const auto* a, const auto* b) {
        return a->y() < b->y();
    });
    const auto* upper = inScreenOrder[0];
    const auto* lower = inScreenOrder[1];
    QCOMPARE(lower->y(), upper->y() + upper->height());
    const qreal gap = upper->height() - upper->chart()->plotArea().bottom()
        + lower->chart()->plotArea().top();
    QVERIFY(gap <= 19.0);
    for (auto* chart : charts) {
        QVERIFY(qAbs(chart->chart()->plotArea().left() - charts[0]->chart()->plotArea().left()) < 1);
        QVERIFY(qAbs(chart->chart()->plotArea().right() - charts[0]->chart()->plotArea().right()) < 1);
    }
    auto* y = qobject_cast<QValueAxis*>(charts[0]->chart()->axes(Qt::Vertical).first());
    QVERIFY(y->min() < 10 && y->max() > 20);
    const double span = y->max() - y->min();
    charts[0]->ZoomY(1.25);
    QVERIFY(y->max() - y->min() > span);
    area.RefreshData();
    QVERIFY(y->max() - y->min() > span);
    charts[0]->ResetYZoom();
    QVERIFY(qAbs(y->max() - y->min() - span) < 1e-8);
    QTest::mouseDClick(charts[1]->viewport(), Qt::LeftButton);
    QVERIFY(charts[0]->isHidden() && !charts[1]->isHidden() && charts[2]->isHidden());
    QTest::qWait(100);
    const auto verifyPaintedLayout = [](SignalChartView* view) {
        const QRectF plot = view->chart()->plotArea();
        auto* axis = dynamic_cast<CompactValueAxis*>(view->chart()->axes(Qt::Vertical).first());
        QVERIFY(axis);
        QCOMPARE(axis->labelsFont().pointSizeF(), 9.0);
        QCOMPARE(axis->labelsFont().weight(), QFont::Normal);
        QVERIFY2(plot.left() <= std::max(44.0, view->YLabelWidth() + 15.0),
                 qPrintable(QString::number(plot.left())));
        const QString bottomText = axis->categoriesLabels().first();
        bool foundBottomTick = false;
        for (auto* item : view->scene()->items()) {
            QString text;
            if (auto* label = dynamic_cast<QGraphicsTextItem*>(item)) text = label->toPlainText();
            else if (auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item)) text = label->text();
            // Qt's rich-text axis item may normalize the fixed-width padding.
            if (text.trimmed() != bottomText.trimmed() || !item->isVisible()) continue;
            const auto center = view->chart()->mapFromScene(item->sceneBoundingRect().center());
            if (center.x() >= plot.left()) continue;
            const QRectF labelBounds = view->chart()->mapFromScene(item->sceneBoundingRect()).boundingRect();
            QVERIFY2(labelBounds.left() >= 0, qPrintable(QString::number(labelBounds.left())));
            QVERIFY(qAbs(center.y() - plot.bottom()) < 5.0);
            foundBottomTick = true;
        }
        QVERIFY(foundBottomTick);
        const auto image = view->grab().toImage();
        // Bottom-left now hosts the extrema overlay; sample unobscured background.
        const QPoint point = view->mapFromScene(view->chart()->mapToScene(
            QPointF(plot.right() - 13, plot.bottom() - 19)));
        const qreal dpr = image.devicePixelRatio();
        QCOMPARE(image.pixelColor(qRound(point.x() * dpr), qRound(point.y() * dpr)),
                 view->chart()->plotAreaBackgroundBrush().color());
    };
    QVERIFY(charts[1]->chart()->axes(Qt::Horizontal).first()->isVisible());
    verifyPaintedLayout(charts[1]);
    const QString gutterScreenshotDirectory = qEnvironmentVariable("PAT_UI_SCREENSHOT_DIR");
    if (!gutterScreenshotDirectory.isEmpty())
        QVERIFY(area.grab().save(gutterScreenshotDirectory + "/06-compact-y-axis.png"));
    area.resize(1100, 900); QTest::qWait(50);
    verifyPaintedLayout(charts[1]);
    QTest::mouseDClick(charts[1]->viewport(), Qt::LeftButton);
    QVERIFY(!charts[0]->isHidden() && !charts[2]->isHidden());
    QTest::qWait(50);
    verifyPaintedLayout(charts[1]);
    QVERIFY(!charts[1]->chart()->axes(Qt::Horizontal).first()->isVisible());
    charts[1]->SetGuideLines({{GuideOrientation::Horizontal, 5}});
    charts[0]->SetGuideLines({{GuideOrientation::Vertical, .5}});
    charts[0]->GuidesEdited();
    QCOMPARE(charts[1]->GuideLines().size(), 2);
    QCOMPARE(charts[2]->GuideLines().size(), 1);
    charts[0]->SetGuideLines({}); charts[0]->GuidesEdited();
    QCOMPARE(charts[1]->GuideLines().size(), 1);
    QVERIFY(charts[2]->GuideLines().isEmpty());
}

void UiTests::sharedCursorClearsWithoutTrails() {
    QVector<pat::Series> data(3);
    for (int i = 0; i < data.size(); ++i) data[i].samples = {{0, double(i)}, {10, double(i + 1)}};
    ChartArea area;
    area.resize(1000, 850);
    area.SetSeries(&data);
    area.SetDisplayGroups({{{0}, "A", {}, false}, {{1}, "B", {}, false}, {{2}, "C", {}, false}});
    pat::SeriesStatistics stats; stats.maxX = 10; stats.minStep = 1; stats.hasRange = true;
    area.SetStatistics(stats); area.RefreshCharts(); area.show(); QTest::qWait(100);
    const auto charts = area.findChildren<SignalChartView*>();
    QCOMPARE(charts.size(), 3);
    QVector<QImage> clean;
    for (auto* chart : charts) {
        QCOMPARE(chart->viewportUpdateMode(), QGraphicsView::FullViewportUpdate);
        chart->SetGuideLines({{GuideOrientation::Horizontal, .5}});
        chart->HideCursor();
        // Capture the persistent readouts after their coalesced update, so the
        // before/after comparison still detects cursor trails, not new labels.
        QApplication::processEvents();
        clean.append(chart->viewport()->grab().toImage());
    }
    for (int n = 0; n < 60; ++n) {
        auto* source = charts[n % charts.size()];
        const auto plot = source->chart()->plotArea();
        const QPoint point = source->mapFromScene(source->chart()->mapToScene(
            QPointF(plot.left() + plot.width() * (0.1 + .8 * (n % 20) / 20.0), plot.center().y())));
        QMouseEvent move(QEvent::MouseMove, QPointF(point), QPointF(source->viewport()->mapToGlobal(point)),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(source->viewport(), &move);
        QApplication::processEvents();
        for (auto* chart : charts) {
            int cursorCount = 0;
            for (auto* item : chart->chart()->childItems()) {
                if (item->data(0).toString() != "cursorCrosshair") continue;
                ++cursorCount; QVERIFY(item->isVisible());
            }
            QCOMPARE(cursorCount, 1);
        }
    }
    // Leaving the plot for its axes is still inside the widget: clear all peers.
    auto* source = charts.first();
    QMouseEvent outside(QEvent::MouseMove, QPointF(1, 1), QPointF(source->viewport()->mapToGlobal(QPoint(1, 1))),
                        Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(source->viewport(), &outside);
    QApplication::processEvents();
    for (int i = 0; i < charts.size(); ++i) {
        for (auto* item : charts[i]->chart()->childItems())
            if (item->data(0).toString() == "cursorCrosshair") QVERIFY(!item->isVisible());
        QCOMPARE(charts[i]->GuideLines().size(), 1);
        QCOMPARE(charts[i]->viewport()->grab().toImage(), clean[i]);
    }
}

void UiTests::guidePositionInputAndPointerReadouts() {
    QVector<pat::Series> data(1);
    data[0].samples = {{0, 0}, {10, 10}};
    SignalChartView view;
    view.resize(800, 400);
    view.Configure("test", "m", "s", false, {Qt::cyan}, {0}, {data[0].samples}, &data, 0, 10, 0, 10, 0);
    view.show(); QTest::qWait(50);
    const QPoint center = view.mapFromScene(view.chart()->mapToScene(view.chart()->plotArea().center()));
    QMouseEvent move(QEvent::MouseMove, QPointF(center), QPointF(view.viewport()->mapToGlobal(center)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &move);
    auto* pointer = view.findChild<QLabel*>("chartMousePosition");
    QVERIFY(pointer && pointer->isVisible());
    QVERIFY(pointer->text().contains("X:") && pointer->text().contains("Y:"));
    const auto input = [&view](const QString& actionText, const QString& number, QPoint position, bool accept) {
        bool triggered = false, filled = false;
        QTimer::singleShot(0, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            for (auto* action : menu->actions()) if (action->text() == actionText) {
                triggered = true;
                QTimer::singleShot(0, [&] {
                    auto* dialog = view.findChild<QInputDialog*>();
                    if (!dialog) return;
                    filled = true; dialog->setTextValue(number);
                    if (accept) dialog->accept(); else dialog->reject();
                });
                action->trigger(); break;
            }
            menu->close();
        });
        QContextMenuEvent context(QContextMenuEvent::Mouse, position, view.viewport()->mapToGlobal(position));
        QApplication::sendEvent(view.viewport(), &context);
        return triggered && filled;
    };
    QVERIFY(input("输入横向辅助线位置…", "2.25", center, true));
    QVERIFY(input("输入垂向辅助线位置…", "2.5e0", center, true));
    QCOMPARE(view.GuideLines().size(), 2);
    QCOMPARE(view.GuideLines()[0].value, 2.25);
    QCOMPARE(view.GuideLines()[1].value, 2.5);
    const QPoint linePoint = view.mapFromScene(view.chart()->mapToScene(view.chart()->mapToPosition({7, 2.25}, view.chart()->series().first())));
    QVERIFY(input("设置辅助线位置…", "3.125", linePoint, true));
    QCOMPARE(view.GuideLines()[0].value, 3.125);
    QVERIFY(input("输入横向辅助线位置…", "9", center, false));
    QCOMPARE(view.GuideLines().size(), 2);
}

void UiTests::visibleRangeExtrema() {
    QVector<pat::Series> source(1);
    source[0].name = "A";
    source[0].unit = "m";
    source[0].samples = {{0, -999}, {1, 2}, {2, 7}, {3, qQNaN()}, {4, 999}};
    ChartArea area;
    area.resize(900, 450);
    area.SetSeries(&source);
    area.SetDisplayGroups({{{0}, "A", "m", false}});
    area.SetDisplayTransforms({{0, {-2, 1}}});
    pat::SeriesStatistics stats; stats.maxX = 4; stats.minStep = 1; stats.hasRange = true;
    area.SetStatistics(stats); area.RefreshCharts(); area.show();
    area.SetVisibleRange(1, 3);
    const auto summary = [&area] {
        QString result;
        for (auto* view : area.findChildren<SignalChartView*>())
            for (auto* item : view->chart()->childItems()) {
                auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
                if (label && label->isVisible() && label->toolTip().contains("max:"))
                    result += label->toolTip();
            }
        return result;
    };
    QTRY_VERIFY(summary().contains("max: -3 m\nmin: -13 m"));
    QVERIFY(!summary().contains("A"));
    auto* extremaView = area.findChild<SignalChartView*>();
    QGraphicsSimpleTextItem* extrema = nullptr;
    for (auto* item : extremaView->chart()->childItems()) {
        auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
        if (label && label->toolTip().contains("max:")) extrema = label;
    }
    QVERIFY(extrema);
    QVERIFY(extrema->pos().y() > extremaView->chart()->plotArea().top());
    QVERIFY(extrema->pos().y() < extremaView->chart()->plotArea().center().y());
    extremaView->SetGuideLines({{GuideOrientation::Vertical, 1.5}, {GuideOrientation::Horizontal, -5}});
    int guideParts = 0;
    for (auto* item : extremaView->chart()->childItems()) {
        auto* line = dynamic_cast<QGraphicsLineItem*>(item);
        if (!line || (line->zValue() != 959 && line->zValue() != 960)) continue;
        ++guideParts;
        QVERIFY(line->pen().widthF() <= 2.0);
        QVERIFY(line->pen().isCosmetic());
        QVERIFY(line->zValue() < extrema->zValue());
    }
    QCOMPARE(guideParts, 4);
    extremaView->SetCursorX(1.5);
    QGraphicsSimpleTextItem* reading = nullptr;
    for (auto* item : extremaView->chart()->childItems()) {
        auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
        if (label && label->isVisible() && label->text().contains("k:")) {
            QVERIFY(!label->sceneBoundingRect().intersects(extrema->sceneBoundingRect()));
            reading = label;
        }
    }
    QVERIFY(reading);
    const auto dragBlock = [extremaView](QGraphicsSimpleTextItem* block, QPoint delta) {
        const QPoint start = extremaView->mapFromScene(block->sceneBoundingRect().center());
        QTest::mousePress(extremaView->viewport(), Qt::LeftButton, Qt::NoModifier, start);
        const QPoint end = start + delta;
        QMouseEvent move(QEvent::MouseMove, QPointF(end),
                         QPointF(extremaView->viewport()->mapToGlobal(end)),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(extremaView->viewport(), &move);
        QTest::mouseRelease(extremaView->viewport(), Qt::LeftButton, Qt::NoModifier, end);
    };
    const auto before = extrema->pos();
    dragBlock(extrema, {120, 70});
    QVERIFY((extrema->pos() - before).manhattanLength() > 50);
    const auto moved = extrema->pos();
    area.SetVisibleRange(1, 3);
    QCOMPARE(extrema->pos(), moved);
    extremaView->SetCursorX(1.5);
    const auto followingPosition = reading->pos();
    extremaView->SetCursorX(1.7);
    QVERIFY(reading->pos() != followingPosition);
    bool detached = false;
    QTimer::singleShot(0, [&detached] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) return;
        auto* action = menu->findChild<QAction*>("detachCursorBlocks");
        if (action && !action->isChecked()) { action->trigger(); detached = action->isChecked(); }
        menu->close();
    });
    QContextMenuEvent detachContext(QContextMenuEvent::Mouse, QPoint(80, 80),
                                   extremaView->viewport()->mapToGlobal(QPoint(80, 80)));
    QApplication::sendEvent(extremaView->viewport(), &detachContext);
    QVERIFY(detached);
    const auto beforeReading = reading->pos();
    dragBlock(reading, {60, 60});
    QVERIFY((reading->pos() - beforeReading).manhattanLength() > 20);
    const auto movedReading = reading->pos();
    extremaView->SetCursorX(1.6);
    QCOMPARE(reading->pos(), movedReading);
    dragBlock(extrema, {4000, 4000});
    QVERIFY(extremaView->chart()->plotArea().contains(extrema->mapRectToParent(extrema->boundingRect())));
    area.resize(750, 350);
    QTest::qWait(30);
    QVERIFY(extremaView->chart()->plotArea().contains(extrema->mapRectToParent(extrema->boundingRect())));
    bool resetInfo = false;
    QTimer::singleShot(0, [&resetInfo] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) return;
        for (auto* action : menu->actions()) {
            if (action->text() == QStringLiteral("还原信息块位置")) {
                action->trigger(); resetInfo = true; break;
            }
        }
        menu->close();
    });
    QContextMenuEvent infoContext(QContextMenuEvent::Mouse, QPoint(80, 80),
                                 extremaView->viewport()->mapToGlobal(QPoint(80, 80)));
    QApplication::sendEvent(extremaView->viewport(), &infoContext);
    QVERIFY(resetInfo);
    extremaView->SetCursorX(1.5);
    const auto resetPosition = reading->pos();
    extremaView->SetCursorX(1.7);
    QVERIFY(reading->pos() != resetPosition);
    QVERIFY(extrema->pos().y() < extremaView->chart()->plotArea().center().y());
    area.SetVisibleRange(2.5, 3.5);
    QTRY_VERIFY(summary().contains("max: —\nmin: —"));
    auto* view = area.findChild<SignalChartView*>();
    bool empty = false;
    for (auto* item : view->chart()->childItems()) {
        auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
        if (label && label->toolTip().contains("当前区间无有效数据")) empty = true;
    }
    QVERIFY(empty);
}

void UiTests::trajectoryVisibilityKeepsHistory() {
    MainWindow window;
    QString error;
    QVERIFY(window.formatDocument_.LoadFromFile(QString::fromUtf8(PAT_SOURCE_DIR) + "/samples/cp01_b3_navigation.json", error));
    window.BuildSignalTree(); window.UpdateCharts();
    QVERIFY(window.windowTitle().contains("cp01_b3_navigation.json"));
    QVERIFY(window.findChild<QLabel*>("currentFileHeader")->toolTip().contains("cp01_b3_navigation.json"));
    TrajectoryView view;
    view.ConfigureSignals(window.formatDocument_.Format());
    QVector<pat::Series> data(window.formatDocument_.Format().signalFormats.size());
    for (int i = 0; i < data.size(); ++i) data[i].samples = {{0, double(i)}, {1, double(i+1)}, {2, double(i+2)}};
    view.SetDataSource(&data, pat::TrajectoryPairing::SampleIndex); view.RefreshNow();
    auto* plot = view.findChild<TrajectoryPlotWidget*>();
    QVERIFY(plot);
    auto* toggle = plot->findChild<QCheckBox*>(QStringLiteral("trajectoryTrackVisible_%1_0").arg(plot->PlotId()));
    QVERIFY(toggle);
    const auto history = plot->HistoryPointCount();
    QVERIFY(history > 0);
    auto* chart = plot->findChild<QChartView*>();
    QVERIFY(chart->renderHints().testFlag(QPainter::Antialiasing));
    auto* aspect = plot->findChild<QCheckBox*>("trajectoryEqualAspect");
    QVERIFY(aspect);
    QVERIFY(!aspect->isChecked());
    view.resize(1100, 650);
    view.show();
    aspect->setChecked(true);
    const auto equalUnits = [chart] {
        const auto* x = qobject_cast<QValueAxis*>(chart->chart()->axes(Qt::Horizontal).first());
        const auto* y = qobject_cast<QValueAxis*>(chart->chart()->axes(Qt::Vertical).first());
        const auto area = chart->chart()->plotArea();
        return std::abs((x->max()-x->min()) / area.width()
                      / ((y->max()-y->min()) / area.height()) - 1) < 0.001;
    };
    QTRY_VERIFY(equalUnits());
    view.resize(700, 900);
    QTRY_VERIFY(equalUnits());
    QCOMPARE(plot->HistoryPointCount(), history);
    auto* extrema = plot->findChild<QLabel*>("trajectoryExtrema");
    const QPoint center2D = chart->mapFromScene(chart->chart()->mapToScene(chart->chart()->plotArea().center()));
    QMouseEvent position2D(QEvent::MouseMove, QPointF(center2D), QPointF(chart->viewport()->mapToGlobal(center2D)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(chart->viewport(), &position2D);
    auto* pointer2D = plot->findChild<QLabel*>("trajectory2DMousePosition");
    QVERIFY(pointer2D && pointer2D->isVisible() && pointer2D->text().contains("X:"));
    QVERIFY(extrema && extrema->text().startsWith("max:") && extrema->text().contains("\nmin:"));
    QCOMPARE(extrema->text().count('\n'), 1);
    QVERIFY(extrema->font().pointSizeF() < plot->font().pointSizeF());
    auto* xAxis = qobject_cast<QValueAxis*>(chart->chart()->axes(Qt::Horizontal).first());
    xAxis->setRange(1000, 1001);
    QContextMenuEvent context(QContextMenuEvent::Mouse, QPoint(80, 80),
                             chart->viewport()->mapToGlobal(QPoint(80, 80)));
    QApplication::sendEvent(chart->viewport(), &context);
    auto* reset = plot->findChild<QAction*>("resetTrajectoryView");
    QVERIFY(reset);
    reset->trigger();
    for (auto* menu : plot->findChildren<QMenu*>()) menu->close();
    QTRY_VERIFY(xAxis->min() < 1000);
    QTRY_VERIFY(equalUnits());
    QCOMPARE(plot->HistoryPointCount(), history);
    toggle->setChecked(false);
    QVERIFY(extrema->text().contains("无可见轨迹"));
    for (auto* series : chart->chart()->series()) QVERIFY(!series->isVisible());
    QCOMPARE(plot->HistoryPointCount(), history);
    QVERIFY(!plot->Snapshots().first().visible);
    auto* other = view.AddPlot(TrajectoryDimension::TwoD);
    view.show();
    auto* title = plot->findChild<QLabel*>(QStringLiteral("trajectoryDragHandle_%1").arg(plot->PlotId()));
    QVERIFY(title);
    QTest::mouseDClick(title, Qt::LeftButton);
    QVERIFY(other->isHidden());
    QTest::mouseDClick(title, Qt::LeftButton);
    QVERIFY(!other->isHidden());
    toggle->setChecked(true);
    for (auto* series : chart->chart()->series()) {
        if (series->objectName() != "trajectoryTimeCursorPoint") QVERIFY(series->isVisible());
    }
    QCOMPARE(plot->HistoryPointCount(), history);
    auto* plot3D = view.AddPlot(TrajectoryDimension::ThreeD);
    view.RefreshNow(); QTest::qWait(50);
    auto* canvas3D = plot3D->findChild<QWidget*>(QStringLiteral("trajectory3DCanvas_%1").arg(plot3D->PlotId()));
    QVERIFY(canvas3D);
    canvas3D->grab(); // Populate the projection cache used for picking.
    const QPoint center3D = canvas3D->rect().adjusted(48, 28, -24, -42).center();
    QMouseEvent position3D(QEvent::MouseMove, QPointF(center3D), QPointF(canvas3D->mapToGlobal(center3D)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(canvas3D, &position3D);
    auto* pointer3D = canvas3D->findChild<QLabel*>("trajectory3DMousePosition");
    QVERIFY(pointer3D && pointer3D->isVisible());
    QVERIFY2(pointer3D->text().contains("Z:"), qPrintable(pointer3D->text()));
    QEvent leave3D(QEvent::Leave);
    QApplication::sendEvent(canvas3D, &leave3D);
    QVERIFY(!pointer3D->isVisible());
}

void UiTests::displayProcessingWorksWithLiveMergedCharts() {
    MainWindow window;
    QString error;
    const QString root = QString::fromUtf8(PAT_SOURCE_DIR);
    QVERIFY2(window.formatDocument_.LoadFromFile(
                 root + QStringLiteral("/samples/cp01_b3_navigation.json"), error),
             qPrintable(error));
    window.BuildSignalTree();
    window.liveSession_.Reset(window.formatDocument_.Format());
    window.liveMode_ = true;
    window.signalTreeController_->SetSignalsChecked({0, 1}, true);
    window.displayGroupManager_.MergeSignals({0, 1}, window.formatDocument_.Format(), error);
    window.seriesProcessing_.SetTransform(0, {2.0, 10.0});
    QVERIFY2(window.CreateDifference(0, 1, error), qPrintable(error));
    QVERIFY2(window.CreateSum(0, 1, error), qPrintable(error));

    QVector<double> values(
        static_cast<qsizetype>(window.formatDocument_.Format().signalFormats.size()), 0.0);
    values[0] = 3.0;
    values[1] = 1.0;
    QVERIFY(window.liveSession_.Append(0, values));
    window.seriesProcessing_.AppendLive(0, values);
    values[0] = 5.0;
    values[1] = 2.0;
    QVERIFY(window.liveSession_.Append(1, values));
    window.seriesProcessing_.AppendLive(1, values);
    window.liveSession_.UpdateStatistics();
    window.UpdateCharts();
    window.show();

    auto views = window.chartArea_->findChildren<SignalChartView*>();
    QCOMPARE(views.size(), 3);
    SignalChartView* merged = nullptr;
    SignalChartView* difference = nullptr;
    SignalChartView* sum = nullptr;
    for (auto* view : views) {
        if (view->SeriesIndices() == QVector<int>({0, 1})) merged = view;
        if (view->SeriesIndices() == QVector<int>({-1})) difference = view;
        if (view->SeriesIndices() == QVector<int>({-2})) sum = view;
    }
    QVERIFY(merged);
    QVERIFY(difference);
    QVERIFY(sum);
    const auto mergedLines = merged->chart()->series();
    QCOMPARE(mergedLines.size(), 2);
    auto* transformed = qobject_cast<QLineSeries*>(mergedLines[0]);
    auto* unchanged = qobject_cast<QLineSeries*>(mergedLines[1]);
    QVERIFY(transformed);
    QVERIFY(unchanged);
    QCOMPARE(transformed->points(), (QList<QPointF>{{0, 16}, {1, 20}}));
    QCOMPARE(unchanged->points(), (QList<QPointF>{{0, 1}, {1, 2}}));
    QVERIFY(transformed->name().contains(QStringLiteral("×2")));

    auto* differenceLine = qobject_cast<QLineSeries*>(difference->chart()->series().first());
    QVERIFY(differenceLine);
    QCOMPARE(differenceLine->points(), (QList<QPointF>{{0, 2}, {1, 3}}));
    QVERIFY(differenceLine->name().contains(QStringLiteral("滚转角 - 俯仰角")));
    QVERIFY(differenceLine->name().contains(QStringLiteral("来源")));

    auto* sumLine = qobject_cast<QLineSeries*>(sum->chart()->series().first());
    QVERIFY(sumLine);
    QCOMPARE(sumLine->points(), (QList<QPointF>{{0, 4}, {1, 7}}));
    QVERIFY(sumLine->name().contains(QStringLiteral("滚转角 + 俯仰角")));
    QVERIFY(sumLine->name().contains(QStringLiteral("来源")));

    merged->SetCursorX(1.0);
    bool sawTransformedCursor = false;
    for (auto* item : merged->chart()->scene()->items()) {
        auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
        if (label && label->text().contains(QStringLiteral("v:20.0000"))) {
            sawTransformedCursor = true;
        }
    }
    QVERIFY(sawTransformedCursor);

    values[0] = 9.0;
    values[1] = 4.0;
    QVERIFY(window.liveSession_.Append(2, values));
    window.seriesProcessing_.AppendLive(2, values);
    window.liveSession_.UpdateStatistics();
    window.chartArea_->SetStatistics(window.liveSession_.Statistics());
    window.chartArea_->RefreshLiveData(true);
    QCOMPARE(transformed->points().last(), QPointF(2, 28));
    QCOMPARE(differenceLine->points().last(), QPointF(2, 5));
    QCOMPARE(sumLine->points().last(), QPointF(2, 13));
}

void UiTests::spatialPlotsKeepHistoryMergeAndApplyTransforms() {
    pat::FormatDefinition format;
    QString error;
    const QString root = QString::fromUtf8(PAT_SOURCE_DIR);
    QVERIFY2(pat::LoadFormatFromJson(root + QStringLiteral("/samples/cp01_b3_navigation.json"),
                                     format, error), qPrintable(error));

    QVector<pat::Series> source(static_cast<qsizetype>(format.signalFormats.size()));
    for (int signal = 0; signal < source.size(); ++signal) {
        source[signal].name = format.signalFormats[static_cast<size_t>(signal)].name;
        source[signal].unit = format.signalFormats[static_cast<size_t>(signal)].unit;
    }

    TrajectoryView view;
    view.resize(1000, 800);
    view.ConfigureSignals(format);
    auto plots = view.findChildren<TrajectoryPlotWidget*>();
    QCOMPARE(plots.size(), 1);
    auto* first2D = plots.first();
    auto* firstRemove = first2D->findChild<QToolButton*>(
        QStringLiteral("removeTrajectoryPlot_%1").arg(first2D->PlotId()));
    QVERIFY(firstRemove);
    QVERIFY(firstRemove->isEnabled());
    QVERIFY(firstRemove->accessibleName().contains(QStringLiteral("删除子图")));
    QVERIFY(!firstRemove->icon().isNull());
    QVERIFY(firstRemove->autoRaise());
    QVERIFY(firstRemove->minimumWidth() < 100);
    auto* second2D = view.AddPlot(TrajectoryDimension::TwoD);
    auto* plot3D = view.AddPlot(TrajectoryDimension::ThreeD);
    QCOMPARE(view.PlotCount(), 3);
    QCOMPARE(first2D->Dimension(), TrajectoryDimension::TwoD);
    QCOMPARE(plot3D->Dimension(), TrajectoryDimension::ThreeD);
    QVERIFY(plot3D->findChild<QWidget*>(QStringLiteral("trajectory3DCanvas_%1")
                                           .arg(plot3D->PlotId())));

    const auto appendWindow = [&source](int begin) {
        for (int signal = 0; signal < source.size(); ++signal) {
            source[signal].samples.clear();
            source[signal].samples.append(QPointF(begin, signal * 100.0 + begin));
            source[signal].samples.append(QPointF(begin + 1, signal * 100.0 + begin + 1));
        }
    };
    appendWindow(0);
    view.SetDataSource(&source, pat::TrajectoryPairing::SampleIndex);
    QCOMPARE(first2D->HistoryPointCount(), 2);
    QCOMPARE(second2D->HistoryPointCount(), 2);
    QCOMPARE(plot3D->HistoryPointCount(), 2);

    // Simulate the live source ring buffer dropping old samples. Each spatial subplot
    // must retain its own complete session history.
    appendWindow(2);
    view.RequestRefresh();
    QCOMPARE(first2D->HistoryPointCount(), 4);
    QCOMPARE(second2D->HistoryPointCount(), 4);
    QCOMPARE(plot3D->HistoryPointCount(), 4);
    view.SetPaused(true);
    appendWindow(4);
    view.RequestRefresh();
    QCOMPARE(first2D->HistoryPointCount(), 6);
    QCOMPARE(second2D->HistoryPointCount(), 6);
    QCOMPARE(plot3D->HistoryPointCount(), 6);

    const int targetId = first2D->PlotId();
    QVERIFY2(view.MergePlots(second2D->PlotId(), targetId, error), qPrintable(error));
    QCOMPARE(view.PlotCount(), 2);
    QCOMPARE(first2D->TrackCount(), 2);
    QCOMPARE(first2D->HistoryPointCount(0), 6);
    QCOMPARE(first2D->HistoryPointCount(1), 6);
    QVERIFY(!view.MergePlots(plot3D->PlotId(), targetId, error));
    QVERIFY(error.contains(QStringLiteral("不能合并")));
    QCOMPARE(view.PlotCount(), 2);

    auto* xCombo = first2D->findChild<QComboBox*>(QStringLiteral("trajectoryXCombo"));
    QVERIFY(xCombo);
    const int xSignal = xCombo->currentData().toInt();
    QVERIFY(xSignal >= 0);
    QHash<int, pat::DisplayTransform> transforms;
    transforms.insert(xSignal, {2.0, 10.0});
    view.SetDisplayTransforms(transforms);
    auto* chartView = first2D->findChild<QChartView*>();
    QVERIFY(chartView);
    QLineSeries* firstLine = nullptr;
    for (auto* series : chartView->chart()->series()) {
        if ((firstLine = qobject_cast<QLineSeries*>(series))) break;
    }
    QVERIFY(firstLine);
    QCOMPARE(firstLine->points().size(), 6);
    QCOMPARE(firstLine->points().first().x(), xSignal * 200.0 + 10.0);
    QCOMPARE(first2D->HistoryPointCount(), 6);

    auto* remove3D = plot3D->findChild<QToolButton*>(
        QStringLiteral("removeTrajectoryPlot_%1").arg(plot3D->PlotId()));
    QVERIFY(remove3D);
    remove3D->click();
    QCOMPARE(view.PlotCount(), 1);
    firstRemove->click();
    QCOMPARE(view.PlotCount(), 0);
    auto* emptyState = view.findChild<QLabel*>(QStringLiteral("emptyTrajectoryState"));
    QVERIFY(emptyState);
    QVERIFY(!emptyState->isHidden());
    QCOMPARE(view.AddPlot(TrajectoryDimension::ThreeD)->Dimension(),
             TrajectoryDimension::ThreeD);
    QCOMPARE(view.PlotCount(), 1);
}

void UiTests::exactFieldSearchComesFirst() {
    MainWindow window;
    QString error;
    QVERIFY2(window.formatDocument_.LoadFromJsonText(QStringLiteral(R"({"record_size":3,"signals":[
        {"name":"health","value_type":"uint8","byte_offset":0},
        {"name":"alt_gps","value_type":"uint8","byte_offset":1},
        {"name":"alt","unit":"m","value_type":"uint8","byte_offset":2}]})"), error), qPrintable(error));
    window.BuildSignalTree();
    window.signalSearchEdit_->setText("ALT");
    QCOMPARE(window.signalSearchResults_->topLevelItemCount(), 3);
    QCOMPARE(window.signalSearchResults_->topLevelItem(0)->text(0), "alt");
    const auto& format = window.formatDocument_.Format();
    DifferenceDialog dialog(format, 0, 1);
    dialog.findChild<QLineEdit*>("differenceASearch")->setText("ALT");
    QCOMPARE(dialog.LeftSignal(), 2);

    TrajectoryPlotWidget plot(0, TrajectoryDimension::ThreeD);
    plot.ConfigureSignals(format);
    auto* combo = plot.findChild<QComboBox*>("trajectoryXCombo");
    QVERIFY(combo);
    combo->lineEdit()->selectAll();
    QTest::keyClicks(combo->lineEdit(), "ALT");
    combo->completer()->setCompletionPrefix("ALT");
    auto* matches = combo->completer()->completionModel();
    QCOMPARE(matches->rowCount(), 3);
    const auto first = matches->index(0, 0);
    QCOMPARE(first.data(Qt::UserRole).toInt(), 2);
    combo->completer()->activated(first);
    QCOMPARE(combo->currentData().toInt(), 2);
}

void UiTests::signalSearchOperatesOnMainSelection() {
    MainWindow window;
    QString error;
    const QString root = QString::fromUtf8(PAT_SOURCE_DIR);
    QVERIFY2(window.formatDocument_.LoadFromFile(
                 root + QStringLiteral("/samples/cp01_b3_navigation.json"), error),
             qPrintable(error));
    window.BuildSignalTree();

    window.signalSearchEdit_->setText(QStringLiteral("组合 经度"));
    QCOMPARE(window.signalSearchResults_->topLevelItemCount(), 1);
    auto* result = window.signalSearchResults_->topLevelItem(0);
    const int signalIndex = result->data(0, SignalTreeWidget::SIGNAL_INDEX_ROLE).toInt();
    QVERIFY(signalIndex >= 0);
    result->setCheckState(0, Qt::Checked);
    QVERIFY(window.signalTreeController_->CollectCheckedSignalIndices().contains(signalIndex));

    window.seriesProcessing_.SetTransform(signalIndex, {1.0, 25.0});
    window.signalSearchEdit_->clear();
    QCOMPARE(window.signalSearchResults_->topLevelItemCount(), 0);
    QVERIFY(window.signalSearchResults_->isHidden());
    QVERIFY(window.signalTreeController_->CollectCheckedSignalIndices().contains(signalIndex));
    QCOMPARE(window.seriesProcessing_.Transform(signalIndex).offset, 25.0);

    window.signalSearchEdit_->setText(QStringLiteral("COMBINED-NAME-NOT-PRESENT"));
    QCOMPARE(window.signalSearchResults_->topLevelItemCount(), 0);
    QVERIFY(!window.signalSearchResults_->isHidden());
    QVERIFY(window.findChild<QLabel*>("signalSearchCaption")->text().contains("没有匹配"));
    window.signalSearchEdit_->setText(QStringLiteral("角"));
    QVERIFY(window.signalSearchResults_->topLevelItemCount() > 1);
}

void UiTests::trajectoryTabPlotsOfflineCoordinates() {
    MainWindow window;
    QString error;
    const QString root = QString::fromUtf8(PAT_SOURCE_DIR);
    QVERIFY2(window.formatDocument_.LoadFromFile(
                 root + QStringLiteral("/samples/cp01_b3_navigation.json"), error),
             qPrintable(error));
    window.BuildSignalTree();
    QVERIFY2(window.dataSession_.Load(root + QStringLiteral("/samples/cp01_b3_synthetic.hex"),
                                      window.formatDocument_.Format(), error), qPrintable(error));
    window.UpdateCharts();
    window.show();

    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("dataViewTabs"));
    QVERIFY(tabs);
    tabs->setCurrentIndex(1);
    auto* view = window.findChild<TrajectoryView*>(QStringLiteral("trajectoryView"));
    QVERIFY(view);
    auto* xCombo = view->findChild<QComboBox*>(QStringLiteral("trajectoryXCombo"));
    auto* yCombo = view->findChild<QComboBox*>(QStringLiteral("trajectoryYCombo"));
    auto* groupCombo = view->findChild<QComboBox*>(QStringLiteral("trajectoryGroupCombo"));
    QVERIFY(xCombo);
    QVERIFY(yCombo);
    QVERIFY(groupCombo);
    QVERIFY(groupCombo->isEditable());
    QVERIFY(xCombo->isEditable());
    QCOMPARE(xCombo->currentText(), QStringLiteral("组合经度 (°)"));
    QCOMPARE(yCombo->currentText(), QStringLiteral("组合纬度 (°)"));
    QCOMPARE(groupCombo->currentData().toString(), QStringLiteral("组合导航/位置"));

    auto* chartView = view->findChild<QChartView*>(QStringLiteral("trajectoryChart"));
    QVERIFY(chartView);
    auto* path = qobject_cast<QLineSeries*>(chartView->chart()->series().first());
    QVERIFY(path);
    QTRY_COMPARE(path->points().size(), 1);
    const int xIndex = xCombo->currentData().toInt();
    const int yIndex = yCombo->currentData().toInt();
    QCOMPARE(path->points().first().x(), window.dataSession_.Series()[xIndex].samples.first().y());
    QCOMPARE(path->points().first().y(), window.dataSession_.Series()[yIndex].samples.first().y());

    const int gnssGroup = groupCombo->findData(QStringLiteral("GNSS/位置"));
    QVERIFY(gnssGroup >= 0);
    groupCombo->setCurrentIndex(gnssGroup);
    QCOMPARE(xCombo->count(), 5);  // Placeholder plus four position signals.
    xCombo->completer()->setCompletionPrefix(QStringLiteral("经度"));
    QVERIFY(xCombo->completer()->completionCount() >= 1);
    const int gnssX = xCombo->findText(QStringLiteral("GNSS经度 (°)"));
    const int gnssY = yCombo->findText(QStringLiteral("GNSS纬度 (°)"));
    QVERIFY(gnssX >= 0);
    QVERIFY(gnssY >= 0);
    xCombo->setCurrentIndex(gnssX);
    yCombo->setCurrentIndex(gnssY);
    QCOMPARE(path->points().first().x(),
             window.dataSession_.Series()[xCombo->currentData().toInt()].samples.first().y());
    QCOMPARE(path->points().first().y(),
             window.dataSession_.Series()[yCombo->currentData().toInt()].samples.first().y());
}

void UiTests::informationMenuShowsVersionAndBundledChangelog() {
    MainWindow window;
    QVERIFY(window.findChild<QAction*>(QStringLiteral("importVmcLogAction")));
    window.show();

    QMenu* helpMenu = nullptr;
    for (auto* action : window.menuBar()->actions()) {
        if (action->text() == QStringLiteral("帮助")) helpMenu = action->menu();
    }
    QVERIFY(helpMenu);

    QAction* versionAction = nullptr;
    QAction* changelogAction = nullptr;
    for (auto* action : helpMenu->actions()) {
        if (action->text().startsWith(QStringLiteral("版本信息"))) versionAction = action;
        if (action->text().startsWith(QStringLiteral("更新日志"))) changelogAction = action;
    }
    QVERIFY(versionAction);
    QVERIFY(changelogAction);

    versionAction->trigger();
    auto* dialog = window.findChild<AboutDialog*>(QStringLiteral("applicationInfoDialog"));
    QVERIFY(dialog);
    QTRY_VERIFY(dialog->isVisible());
    auto* tabs = dialog->findChild<QTabWidget*>(QStringLiteral("infoTabs"));
    QVERIFY(tabs);
    QCOMPARE(tabs->currentIndex(), 0);
    auto* version = dialog->findChild<QLabel*>(QStringLiteral("versionValue"));
    QVERIFY(version);
    QCOMPARE(version->text(), QStringLiteral(PAT_APP_VERSION));

    changelogAction->trigger();
    QCOMPARE(window.findChildren<AboutDialog*>().size(), 1);
    QCOMPARE(tabs->currentIndex(), 1);
    auto* changelog = dialog->findChild<QTextBrowser*>(QStringLiteral("changelogView"));
    QVERIFY(changelog);
    QVERIFY(changelog->toPlainText().contains(QStringLiteral("PAT 更新日志")));
    QVERIFY(changelog->toPlainText().contains(QStringLiteral(PAT_APP_VERSION)));
    QVERIFY(changelog->toPlainText().contains(QStringLiteral("2026-09-21")));
}

void UiTests::plotCsvExportReportsSuccessAfterSaving() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString outputPath = directory.filePath("subplot.csv");
    const QString root = QString::fromUtf8(PAT_SOURCE_DIR);
    MainWindow window;
    QString error;
    QVERIFY2(window.formatDocument_.LoadFromFile(root + "/samples/cp01_b3_navigation.json", error),
             qPrintable(error));
    QVERIFY2(window.dataSession_.Load(root + "/samples/cp01_b3_synthetic.hex",
                                     window.formatDocument_.Format(), error), qPrintable(error));
    window.show();

    QTimer poll;
    connect(&poll, &QTimer::timeout, &window, [&] {
        if (auto* scope = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
            scope->setTextValue(QStringLiteral("全部可用数据"));
            scope->accept();
        } else if (auto* save = qobject_cast<QFileDialog*>(QApplication::activeModalWidget())) {
            auto* edit = save->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"));
            if (!edit) return;
            edit->setText(outputPath);
            QMetaObject::invokeMethod(save, "accept", Qt::DirectConnection);
        }
    });
    QTimer timeout;
    timeout.setSingleShot(true);
    bool timedOut = false;
    connect(&timeout, &QTimer::timeout, &window, [&] {
        timedOut = true;
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) dialog->reject();
    });
    poll.start(20);
    timeout.start(5000);
    window.ExportPlotSamples({0});
    QVERIFY(!timedOut);
    QFile output(outputPath);
    QVERIFY(output.open(QIODevice::ReadOnly));
    QVERIFY(output.readLine().contains("time_sample"));
    QVERIFY(!output.readLine().isEmpty());
    QVERIFY2(window.statusLabel_->text().startsWith(QStringLiteral("已导出 ")),
             qPrintable(window.statusLabel_->text()));
}

void UiTests::openFormatMenuLoadsFile() {
    MainWindow window;
    window.show();
    QAction* openAction = nullptr;
    for (auto* menuAction : window.menuBar()->actions()) {
        if (!menuAction->menu()) continue;
        for (auto* action : menuAction->menu()->actions()) {
            if (action->text().startsWith(QStringLiteral("打开格式"))) openAction = action;
        }
    }
    QVERIFY(openAction);

    const QString formatPath = QString::fromUtf8(PAT_SOURCE_DIR)
                               + QStringLiteral("/samples/cp01_b3_navigation.json");
    bool dialogSeen = false;
    QTimer poll;
    poll.setInterval(20);
    QObject::connect(&poll, &QTimer::timeout, &window, [&]() {
        for (auto* widget : QApplication::topLevelWidgets()) {
            auto* dialog = qobject_cast<QFileDialog*>(widget);
            if (!dialog || !dialog->isVisible()) continue;
            dialogSeen = true;
            poll.stop();
            QTimer::singleShot(100, dialog, [dialog, formatPath]() {
                auto* fileNameEdit = dialog->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"));
                if (!fileNameEdit) return;
                fileNameEdit->setText(formatPath);
                QMetaObject::invokeMethod(dialog, "accept");
            });
            return;
        }
    });
    poll.start();
    QTimer::singleShot(5000, &window, [&]() {
        poll.stop();
        for (auto* widget : QApplication::topLevelWidgets()) {
            if (auto* dialog = qobject_cast<QDialog*>(widget)) dialog->reject();
        }
    });
    openAction->trigger();
    QVERIFY(dialogSeen);
    QVERIFY(window.formatDocument_.HasFormat());
    QCOMPARE(window.formatDocument_.Format().templateId, QStringLiteral("cp01_b3_navigation_output_v2"));
    QVERIFY(window.statusLabel_->text().contains(QStringLiteral("格式已加载")));
}

void UiTests::liveChartsAppearBeforeFirstFrame() {
    int master = -1;
    int slave = -1;
    char path[256]{};
    QCOMPARE(openpty(&master, &slave, path, nullptr, nullptr), 0);
    ::close(slave);

    MainWindow window;
    QString error;
    const QString sourceDir = QString::fromUtf8(PAT_SOURCE_DIR);
    QVERIFY2(window.formatDocument_.LoadFromFile(
                 sourceDir + QStringLiteral("/samples/cp01_b3_navigation.json"), error),
             qPrintable(error));
    window.BuildSignalTree();
    window.signalTreeController_->SetSignalsChecked({0}, true);
    window.UpdateCharts();
    window.show();
    auto* dock = window.findChild<QDockWidget*>(QStringLiteral("serialCaptureDock"));
    QVERIFY(dock);
    QVERIFY(!dock->isVisible());
    dock->toggleViewAction()->trigger();
    QTRY_VERIFY(dock->isVisible());
    QCOMPARE(window.chartArea_->findChildren<SignalChartView*>().size(), 1);
    QVERIFY(!window.liveSession_.HasData());

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    window.portCombo_->addItem(QStringLiteral("测试串口"), QString::fromLocal8Bit(path));
    window.portCombo_->setCurrentIndex(window.portCombo_->count() - 1);
    window.logDirectoryEdit_->setText(dir.path());
    window.StartSerialCapture();
    QTRY_VERIFY_WITH_TIMEOUT(window.statusLabel_->text().contains(QStringLiteral("串口已打开")), 3000);
    QCOMPARE(window.chartArea_->findChildren<SignalChartView*>().size(), 1);
    QVERIFY(!window.liveSession_.HasData());

    QFile sample(sourceDir + QStringLiteral("/samples/cp01_b3_synthetic.hex"));
    QVERIFY(sample.open(QIODevice::ReadOnly));
    const QByteArray frame = QByteArray::fromHex(sample.readAll());
    QCOMPARE(::write(master, frame.constData(), static_cast<size_t>(frame.size())), ssize_t(frame.size()));
    QTRY_VERIFY_WITH_TIMEOUT(window.liveSession_.HasData(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(window.captureStatsLabel_->text().contains(QStringLiteral("已解析 1 帧")), 3000);
    QCOMPARE(window.chartArea_->findChildren<SignalChartView*>().size(), 1);
    QCOMPARE(window.liveSession_.SeriesData()[0].samples.size(), 1);
    const auto& signalFormats = window.formatDocument_.Format().signalFormats;
    const auto findSignal = [&signalFormats](const QString& name) {
        for (int i = 0; i < static_cast<int>(signalFormats.size()); ++i) {
            if (signalFormats[static_cast<size_t>(i)].name == name) return i;
        }
        return -1;
    };
    const int activeBit = findSignal(QStringLiteral("系统状态1_导航运行"));
    const int inactiveBit = findSignal(QStringLiteral("系统状态1_GNSS航迹角有效"));
    QVERIFY(activeBit >= 0);
    QVERIFY(inactiveBit >= 0);
    QCOMPARE(window.liveSession_.SeriesData()[activeBit].samples.first().y(), 1.0);
    QCOMPARE(window.liveSession_.SeriesData()[inactiveBit].samples.first().y(), 0.0);

    auto* view = window.chartArea_->findChild<SignalChartView*>();
    QVERIFY(view);
    auto* plotted = qobject_cast<QLineSeries*>(view->chart()->series().first());
    QVERIFY(plotted);
    QTRY_COMPARE(plotted->points().size(), 1);
    window.pauseDisplayButton_->click();
    QCOMPARE(::write(master, frame.constData(), static_cast<size_t>(frame.size())), ssize_t(frame.size()));
    QTRY_VERIFY_WITH_TIMEOUT(window.captureStatsLabel_->text().contains(QStringLiteral("已解析 2 帧")), 3000);
    QCOMPARE(window.liveSession_.SeriesData()[0].samples.size(), 2);
    QCOMPARE(plotted->points().size(), 1);
    window.pauseDisplayButton_->click();
    QTRY_COMPARE(plotted->points().size(), 2);

    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("dataViewTabs"));
    QVERIFY(tabs);
    tabs->setCurrentIndex(1);
    auto* trajectory = window.findChild<TrajectoryView*>(QStringLiteral("trajectoryView"));
    QVERIFY(trajectory);
    auto* trajectoryChart = trajectory->findChild<QChartView*>(QStringLiteral("trajectoryChart"));
    QVERIFY(trajectoryChart);
    auto* track = qobject_cast<QLineSeries*>(trajectoryChart->chart()->series().first());
    QVERIFY(track);
    QTRY_COMPARE(track->points().size(), 2);
    QCOMPARE(::write(master, frame.constData(), static_cast<size_t>(frame.size())), ssize_t(frame.size()));
    QTRY_COMPARE(track->points().size(), 3);
    window.pauseDisplayButton_->click();
    QCOMPARE(::write(master, frame.constData(), static_cast<size_t>(frame.size())), ssize_t(frame.size()));
    QTRY_VERIFY_WITH_TIMEOUT(window.captureStatsLabel_->text().contains(QStringLiteral("已解析 4 帧")), 3000);
    QCOMPARE(track->points().size(), 3);
    window.pauseDisplayButton_->click();
    QTRY_COMPARE(track->points().size(), 4);
    tabs->setCurrentIndex(0);
    QTRY_COMPARE(plotted->points().size(), 4);

    window.StopSerialCapture();
    QTRY_VERIFY_WITH_TIMEOUT(!window.captureRunning_, 3000);
    ::close(master);
}

void UiTests::chartGroupsGuidesAndAxes() {
    MainWindow window;
    QString error;
    const QString root = QString::fromUtf8(PAT_SOURCE_DIR);
    QVERIFY2(window.formatDocument_.LoadFromFile(root + QStringLiteral("/samples/cp01_b3_navigation.json"), error),
             qPrintable(error));
    QVERIFY2(window.dataSession_.Load(root + QStringLiteral("/samples/cp01_b3_synthetic.hex"),
                                      window.formatDocument_.Format(), error), qPrintable(error));
    window.BuildSignalTree();
    window.signalTreeController_->SetSignalsChecked({0, 7}, true);
    window.UpdateCharts();
    window.show();
    QTest::qWait(100);
    auto* mainSplitter = window.centralWidget()->findChild<QSplitter*>(QString(), Qt::FindDirectChildrenOnly);
    QVERIFY(mainSplitter);
    QVERIFY(mainSplitter->sizes().first() < mainSplitter->sizes().last() / 2);
    auto views = window.chartArea_->findChildren<SignalChartView*>();
    QCOMPARE(views.size(), 2);
    QVERIFY(std::abs(views[0]->chart()->plotArea().left() - views[1]->chart()->plotArea().left()) < 2.0);
    for (auto* view : views) {
        auto* yAxis = qobject_cast<QValueAxis*>(view->chart()->axes(Qt::Vertical).first());
        auto* xAxis = qobject_cast<QValueAxis*>(view->chart()->axes(Qt::Horizontal).first());
        QVERIFY(yAxis);
        QVERIFY(xAxis);
        auto* compact = dynamic_cast<CompactValueAxis*>(yAxis);
        QVERIFY(compact);
        QCOMPARE(compact->categoriesLabels().size(), 3);
        for (const auto& label : compact->categoriesLabels()) QCOMPARE(label.size(), 6);
        QCOMPARE(xAxis->isVisible(), view->ViewIndex() == 1);
        QVERIFY(!xAxis->isTitleVisible());
    }
    QVERIFY(views[0]->chart()->backgroundBrush().color() != views[1]->chart()->backgroundBrush().color());
    QVERIFY(views[0]->minimumHeight() >= 150);
    views[0]->SetCursorX(0.0);
    bool sawTwoLineValue = false;
    for (auto* item : views[0]->chart()->scene()->items()) {
        auto* label = dynamic_cast<QGraphicsSimpleTextItem*>(item);
        if (!label || !label->text().startsWith(QStringLiteral("k:"))) continue;
        QVERIFY(label->text().contains(QStringLiteral("\nv:")));
        QVERIFY(label->boundingRect().height() > QFontMetricsF(label->font()).height() * 1.5);
        sawTwoLineValue = true;
    }
    QVERIFY(sawTwoLineValue);

    views[0]->SetGuideLines({{GuideOrientation::Horizontal, -12.34},
                             {GuideOrientation::Vertical, 0.0}});
    QCOMPARE(views[0]->GuideLines().size(), 2);
    window.UpdateCharts();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    views = window.chartArea_->findChildren<SignalChartView*>();
    QCOMPARE(views.size(), 2);
    QCOMPARE(views[0]->GuideLines().size(), 2);

    window.HandleMergeRequested({0, 7});
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    views = window.chartArea_->findChildren<SignalChartView*>();
    QCOMPARE(views.size(), 1);
    QCOMPARE(views[0]->SeriesIndices().size(), 2);
    window.HandleSplitRequested({0, 7});
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    views = window.chartArea_->findChildren<SignalChartView*>();
    QCOMPARE(views.size(), 2);
    QVERIFY(window.signalTreeController_->CollectCheckedSignalIndices().contains(0));
    QVERIFY(window.signalTreeController_->CollectCheckedSignalIndices().contains(7));

    auto* bottomView = views[1];
    QTest::qWait(20);
    const QRectF plot = bottomView->chart()->plotArea();
    // Use the actual axis margin: compact labels can leave less than 12 px.
    const double axisMarginY = (plot.bottom() + bottomView->chart()->size().height()) / 2.0;
    const QPoint from = bottomView->mapFromScene(bottomView->chart()->mapToScene(
        QPointF(plot.center().x(), axisMarginY)));
    const QPoint to = bottomView->mapFromScene(bottomView->chart()->mapToScene(plot.center()));
    QTest::mousePress(bottomView->viewport(), Qt::LeftButton, Qt::NoModifier, from);
    QMouseEvent drag(QEvent::MouseMove, QPointF(to), QPointF(bottomView->viewport()->mapToGlobal(to)),
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(bottomView->viewport(), &drag);
    QTest::mouseRelease(bottomView->viewport(), Qt::LeftButton, Qt::NoModifier, to);
    QCOMPARE(bottomView->GuideLines().size(), 1);
    QCOMPARE(bottomView->GuideLines().first().orientation, GuideOrientation::Horizontal);
    auto* bottomYAxis = qobject_cast<QValueAxis*>(bottomView->chart()->axes(Qt::Vertical).first());
    QVERIFY(bottomYAxis);
    QVERIFY(bottomView->GuideLines().first().value > bottomYAxis->min());

    const QPoint verticalFrom = bottomView->mapFromScene(bottomView->chart()->mapToScene(
        QPointF(plot.left() - 12.0, plot.center().y())));
    QTest::mousePress(bottomView->viewport(), Qt::LeftButton, Qt::NoModifier, verticalFrom);
    QMouseEvent verticalDrag(QEvent::MouseMove, QPointF(to),
                             QPointF(bottomView->viewport()->mapToGlobal(to)),
                             Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(bottomView->viewport(), &verticalDrag);
    QTest::mouseRelease(bottomView->viewport(), Qt::LeftButton, Qt::NoModifier, to);
    QCOMPARE(bottomView->GuideLines().size(), 2);
    QCOMPARE(bottomView->GuideLines().last().orientation, GuideOrientation::Vertical);
    bottomView->SetGuideLines({});
    QVERIFY(bottomView->GuideLines().isEmpty());
}

void UiTests::guideShowsAllCrossingsAndKeepsCursor() {
    QVector<pat::Series> source(2);
    source[0].name = QStringLiteral("波形");
    source[0].unit = QStringLiteral("V");
    source[0].samples = {{0, 0}, {1, 2}, {2, 0}, {3, 2}, {4, 0}};
    source[1].name = QStringLiteral("斜线");
    source[1].samples = {{0, 2}, {4, 0}};

    SignalChartView view;
    view.resize(800, 300);
    view.Configure(QStringLiteral("测试"), QString(), QStringLiteral("采样序号"), true,
                   {QColor(Qt::cyan), QColor(Qt::green)}, {0, 1},
                   {source[0].samples, source[1].samples}, &source,
                   -1.0, 3.0, 0.0, 4.0, 0);
    view.SetRangeContext({0.0, 4.0, 0.0, 4.0, 0.01, true});
    view.SetGuideLines({{GuideOrientation::Horizontal, 1.0}});
    view.show();
    QTest::qWait(50);

    QGraphicsLineItem* guideItem = nullptr;
    for (auto* item : view.chart()->scene()->items()) {
        auto* line = dynamic_cast<QGraphicsLineItem*>(item);
        if (line && line->zValue() == 960 && line->pen().color() == ThemeFor(AppThemeId::IndoorDark).guideLine) guideItem = line;
    }
    QVERIFY(guideItem);
    auto* persistent = view.findChild<QLabel*>("guidePersistentReadout");
    QVERIFY(persistent);
    QVERIFY(persistent->isVisible());
    QVERIFY(persistent->text().contains("k:0.5"));
    QVERIFY(persistent->styleSheet().contains("dashed"));
    for (double position : {0.1, 1.0, 2.0, 3.0, 3.9}) {
        view.SetCursorX(position);
        for (auto* item : view.chart()->childItems()) {
            auto* cursor = dynamic_cast<QGraphicsSimpleTextItem*>(item);
            if (!cursor || !cursor->isVisible() || !cursor->text().startsWith("k:")) continue;
            const QRect cursorRect = view.mapFromScene(cursor->sceneBoundingRect()).boundingRect();
            QVERIFY2(!persistent->geometry().intersects(cursorRect), "reference readout must avoid live cursor values");
        }
    }
    view.HideCursor();
    QCOMPARE(guideItem->pen().widthF(), 1.0);
    const QPointF chartPoint(view.chart()->plotArea().center().x(), guideItem->line().y1());
    const QPoint viewPoint = view.mapFromScene(view.chart()->mapToScene(chartPoint));
    QSignalSpy moved(&view, &SignalChartView::CursorMoved);
    QSignalSpy left(&view, &SignalChartView::CursorLeft);
    QMouseEvent move(QEvent::MouseMove, QPointF(viewPoint),
                     QPointF(view.viewport()->mapToGlobal(viewPoint)),
                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &move);
    QVERIFY(moved.count() > 0);
    QCOMPARE(left.count(), 0);
    auto* popup = view.findChild<QLabel*>(QStringLiteral("guideHoverPopup"));
    QVERIFY(popup);
    QVERIFY(popup->isVisible());
    const QString tooltip = popup->text();
    QVERIFY2(tooltip.contains(QStringLiteral("key=0.5")), qPrintable(tooltip));
    QVERIFY2(tooltip.contains(QStringLiteral("key=1.5")), qPrintable(tooltip));
    QVERIFY2(tooltip.contains(QStringLiteral("key=2.5")), qPrintable(tooltip));
    QVERIFY2(tooltip.contains(QStringLiteral("key=3.5")), qPrintable(tooltip));
    QVERIFY2(tooltip.contains(QStringLiteral("斜线")), qPrintable(tooltip));
    // Keep the mouse stationary beyond the normal short-tooltip timeout.
    QTest::qWait(11000);
    QVERIFY(popup->isVisible());
    QCOMPARE(left.count(), 0);
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(&view, &leave);
    QVERIFY(!popup->isVisible());
    QVERIFY(persistent->isVisible());
    const auto toggleDeclutter = [&] {
        QTimer::singleShot(0, &view, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            QVERIFY(menu);
            auto* action = menu->findChild<QAction*>("hideGuideReadouts");
            QVERIFY(action); action->trigger(); menu->close();
        });
        QContextMenuEvent context(QContextMenuEvent::Mouse, viewPoint, view.mapToGlobal(viewPoint));
        QCoreApplication::sendEvent(view.viewport(), &context);
    };
    toggleDeclutter();
    QVERIFY(view.GuideReadoutsHidden());
    QVERIFY(!persistent->isVisible());
    QVERIFY(guideItem->isVisible());
    QCoreApplication::sendEvent(view.viewport(), &move);
    QVERIFY(!popup->isVisible());
    toggleDeclutter();
    QTRY_VERIFY(persistent->isVisible());
    QVERIFY(!view.GuideReadoutsHidden());
    QCoreApplication::sendEvent(view.viewport(), &move);
    QVERIFY(popup->isVisible());
    view.SetGuideLines({});
    QVERIFY(!popup->isVisible());
    QVERIFY(view.findChildren<QLabel*>("guidePersistentReadout").isEmpty());
}

void UiTests::timeRangeControlSupportsHandlesAndPanning() {
    TimeRangeControl control;
    control.resize(800, 90);
    auto* start = control.findChild<QDoubleSpinBox*>("timeRangeStart");
    auto* end = control.findChild<QDoubleSpinBox*>("timeRangeEnd");
    QVERIFY(start && end && !start->isEnabled() && !end->isEnabled());
    control.SetExtent(100.0, QStringLiteral("s"), true);
    control.SetSelection(0.0, 100.0);
    control.show();
    QTest::qWait(30);
    auto* bar = control.findChild<QWidget*>("timeRangeBar");
    auto* reset = control.findChild<QPushButton*>("timeRangeReset");
    QVERIFY(bar && start && end && reset);
    QVERIFY(start->isEnabled() && end->isEnabled());
    QVERIFY(start->width() <= 140 && end->width() <= 140);
    QCOMPARE(bar->height(), 38);
    QVERIFY(bar->accessibleDescription().contains("100%"));
    for (AppThemeId themeId : AvailableThemeIds()) {
        const auto& theme = ThemeFor(themeId);
        control.SetTheme(theme);
        QCOMPARE(bar->palette().color(QPalette::Text), theme.text);
        QVERIFY(ContrastRatio(bar->palette().color(QPalette::Text), theme.contentBackground) >= 4.5);
        bar->grab();
    }
    QSignalSpy selected(&control, &TimeRangeControl::RangeSelected);
    const auto at = [bar](double fraction) {
        return QPoint(qRound(10 + fraction * (bar->width() - 20)), bar->height() / 2);
    };
    const auto drag = [&](double from, double to) {
        const int previousCount = selected.count();
        QTest::mousePress(bar, Qt::LeftButton, Qt::NoModifier, at(from));
        QMouseEvent move(QEvent::MouseMove, QPointF(at(to)),
                         QPointF(bar->mapToGlobal(at(to))),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(bar, &move);
        QCOMPARE(selected.count(), previousCount); // No data reload while dragging.
        QTest::mouseRelease(bar, Qt::LeftButton, Qt::NoModifier, at(to));
        QCOMPARE(selected.count(), previousCount + 1);
    };
    drag(0.0, 0.2);
    QVERIFY(std::abs(start->value() - 20.0) < 0.2);
    drag(1.0, 0.6);
    QVERIFY(std::abs(end->value() - 60.0) < 0.2);
    const double span = end->value() - start->value();
    drag(0.4, 0.6);
    QVERIFY(std::abs(start->value() - 40.0) < 0.3);
    QVERIFY(std::abs(end->value() - start->value() - span) < 1e-6);
    reset->click();
    QCOMPARE(start->value(), 0.0);
    QCOMPARE(end->value(), 100.0);
    auto* next = control.findChild<QPushButton*>("timeRangeNext");
    auto* previous = control.findChild<QPushButton*>("timeRangePrevious");
    QVERIFY(next && previous);
    control.SetSelection(20, 40);
    next->click();
    QCOMPARE(start->value(), 40.0);
    QCOMPARE(end->value(), 60.0);
    previous->click();
    QCOMPARE(start->value(), 20.0);
    QCOMPARE(end->value(), 40.0);
    start->setValue(80);
    QVERIFY(QMetaObject::invokeMethod(start, "editingFinished", Qt::DirectConnection));
    QVERIFY(start->value() >= 79.99);
    QVERIFY(end->value() > start->value());
    // The ruler is a percentage of the total extent, not seconds.
    control.SetExtent(200, QStringLiteral("s"), true);
    control.SetSelection(50, 150);
    drag(.25, .5);
    QVERIFY(std::abs(start->value() - 100) < .5);
    QCOMPARE(end->value(), 150.0);
    control.SetExtent(100, QStringLiteral("s"), false);
    QVERIFY(!bar->isEnabled() && !start->isEnabled() && !end->isEnabled());

    MainWindow window;
    window.show();
    auto* switcher = window.findChild<QTabBar*>("dataViewSwitcher");
    auto* fullRange = window.findChild<QPushButton*>("timeRangeReset");
    QVERIFY(switcher && fullRange);
    QTRY_VERIFY(switcher->isVisible());
    QVERIFY(!fullRange->isEnabled());
    QVERIFY(switcher->isEnabled());
    QVERIFY(window.dataViewTabs_->tabBar()->isHidden());
    auto* rangeBar = window.findChild<QWidget*>("timeRangeBar");
    QVERIFY(rangeBar);
    for (int width : {1280, 1520}) {
        window.resize(width, 800);
        QCoreApplication::processEvents();
        QCOMPARE(switcher->mapToGlobal(QPoint(0, 0)).x(),
                 rangeBar->mapToGlobal(QPoint(10, 0)).x());
        QCOMPARE(fullRange->mapToGlobal(QPoint(fullRange->width(), 0)).x(),
                 rangeBar->mapToGlobal(QPoint(rangeBar->width() - 10, 0)).x());
        QVERIFY(switcher->mapToGlobal(switcher->rect().topRight()).x() < fullRange->mapToGlobal(QPoint()).x());
    }
    QTest::mouseClick(switcher, Qt::LeftButton, Qt::NoModifier, switcher->tabRect(1).center());
    QCOMPARE(window.dataViewTabs_->currentIndex(), 1);
    window.dataViewTabs_->setCurrentIndex(0);
    QCOMPARE(switcher->currentIndex(), 0);
}

void UiTests::timeHoverLinksSpatialCursors() {
    MainWindow window;
    QString error;
    QVERIFY(window.formatDocument_.LoadFromFile(QString::fromUtf8(PAT_SOURCE_DIR)
        + "/samples/cp01_b3_navigation.json", error));
    window.BuildSignalTree(); window.UpdateCharts();
    auto* view = window.trajectoryView_;
    QVector<pat::Series> source(window.formatDocument_.Format().signalFormats.size());
    // Record indices are deliberately different from their timestamps.
    for (int signal = 0; signal < source.size(); ++signal)
        for (int i = 0; i < 10; ++i) source[signal].samples.append({i * .25, signal * 100.0 + i});
    auto* plot = view->findChild<TrajectoryPlotWidget*>();
    auto* plot3D = view->AddPlot(TrajectoryDimension::ThreeD);
    view->SetDataSource(&source, pat::TrajectoryPairing::RecordOrder);
    view->SetTimeWindow(.5, 1.5);
    auto* range = window.timeRangeControl_;
    window.dataViewTabs_->setCurrentIndex(1);
    range->SetExtent(2.25, "s", true);
    range->SetSelection(.5, 1.5);
    window.resize(1200, 900); window.show();
    view->RefreshNow();
    QTest::qWait(50);
    auto* bar = range->findChild<QWidget*>("timeRangeBar");
    QScatterSeries* cursor = nullptr;
    for (auto* series : plot->findChild<QChartView*>()->chart()->series())
        if (series->objectName() == "trajectoryTimeCursorPoint") cursor = qobject_cast<QScatterSeries*>(series);
    auto* canvas3D = plot3D->findChild<QWidget*>(QStringLiteral("trajectory3DCanvas_%1").arg(plot3D->PlotId()));
    QVERIFY(bar && cursor && canvas3D);
    QSignalSpy selection(range, &TimeRangeControl::RangeSelected);
    const auto hover = [&](double time) {
        const QPointF pos(10 + time / 2.25 * (bar->width()-20), bar->height()/2.0);
        QMouseEvent event(QEvent::MouseMove, pos, bar->mapToGlobal(pos.toPoint()), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(bar, &event);
    };
    hover(.76);
    QCOMPARE(selection.count(), 0); // Hover never starts a reload/changes the interval.
    QCOMPARE(cursor->count(), 1);
    const int x = plot->findChild<QComboBox*>("trajectoryXCombo")->currentData().toInt();
    QCOMPARE(cursor->points().first().x(), x * 100.0 + 3);
    QCOMPARE(cursor->color(), QColor(Qt::yellow));
    auto* spatialChart = plot->findChild<QChartView*>()->chart();
    auto* xAxis = qobject_cast<QValueAxis*>(spatialChart->axes(Qt::Horizontal).first());
    const auto plotArea = spatialChart->plotArea();
    const QPointF cursorPosition = spatialChart->mapToPosition(cursor->points().first(), cursor);
    const double expectedX = plotArea.left() + (cursor->points().first().x()-xAxis->min())
        / (xAxis->max()-xAxis->min()) * plotArea.width();
    QVERIFY2(std::abs(cursorPosition.x()-expectedX) < 1, qPrintable(QString("cursor %1 axis %2").arg(cursorPosition.x()).arg(expectedX)));
    QCOMPARE(canvas3D->property("timeCursorPointCount").toInt(), 1);
    QVERIFY(plot3D->findChild<QLabel*>("trajectoryTimeCursor")->text().contains("t: 0.75"));
    canvas3D->grab();
    const QString screenshotDirectory = qEnvironmentVariable("PAT_UI_SCREENSHOT_DIR");
    if (!screenshotDirectory.isEmpty()) QVERIFY(window.grab().save(screenshotDirectory + "/05-time-cursor.png"));
    const auto history = plot->HistoryPointCount();
    hover(1.24);
    QCOMPARE(cursor->points().first().x(), x * 100.0 + 5);
    QCOMPARE(plot->HistoryPointCount(), history);
    hover(.1); // Outside the selected time band.
    QCOMPARE(cursor->count(), 0);
    QCOMPARE(canvas3D->property("timeCursorPointCount").toInt(), 0);
    hover(.76);
    QEvent leave(QEvent::Leave); QApplication::sendEvent(bar, &leave);
    QVERIFY(cursor->isVisible() == false);
    QVERIFY(plot->findChild<QLabel*>("trajectoryTimeCursor")->isHidden());
    // The time-series chart is a second source of the same shared time cursor.
    window.chartArea_->HandleCursorMoved(1.0);
    QCOMPARE(cursor->points().first().x(), x * 100.0 + 4);
    view->SetTimeWindow(1.25, 1.5);
    QCOMPARE(cursor->count(), 0);
    view->SetDataSource(&source, pat::TrajectoryPairing::OfflineTimestamp);
    view->RefreshNow();
    window.chartArea_->HandleCursorMoved(1.49);
    QCOMPARE(cursor->points().first().x(), x * 100.0 + 6);
    view->SetDisplayTransforms({{x, {2.0, -10.0}}});
    view->RefreshNow();
    QCOMPARE(cursor->points().first().x(), (x * 100.0 + 6) * 2.0 - 10.0);
    auto* visible = plot->findChild<QCheckBox*>(QStringLiteral("trajectoryTrackVisible_%1_0").arg(plot->PlotId()));
    visible->setChecked(false);
    QCOMPARE(cursor->count(), 0);
    visible->setChecked(true);
    QCOMPARE(cursor->count(), 1);
    window.chartArea_->HandleCursorLeft();
    QCOMPARE(cursor->count(), 0);
}

void UiTests::trajectoryAxesSettleAfterRangeChanges() {
    pat::FormatDefinition format;
    QString error;
    QVERIFY(pat::LoadFormatFromJson(QString::fromUtf8(PAT_SOURCE_DIR)
        + "/samples/cp01_b3_navigation.json", format, error));
    TrajectoryView view;
    view.ConfigureSignals(format);
    QVector<pat::Series> source(format.signalFormats.size());
    for (int signal = 0; signal < source.size(); ++signal)
        for (int i = 0; i < 100; ++i)
            source[signal].samples.append({double(i), 1e9 + signal * .01 + std::sin(i*.1)*.001});
    view.SetDataSource(&source, pat::TrajectoryPairing::RecordOrder);
    view.resize(900, 650); view.show(); view.RefreshNow();
    auto* plot = view.findChild<TrajectoryPlotWidget*>();
    auto* chart = plot->findChild<QChartView*>()->chart();
    auto* x = qobject_cast<QValueAxis*>(chart->axes(Qt::Horizontal).first());
    auto* y = qobject_cast<QValueAxis*>(chart->axes(Qt::Vertical).first());
    for (bool equal : {false, true}) {
        plot->findChild<QCheckBox*>("trajectoryEqualAspect")->setChecked(equal);
        for (int start : {10, 40, 10}) {
            view.SetTimeWindow(start, start+30);
            QTest::qWait(100);
            const QRectF area = chart->plotArea();
            const auto bounds = QList<double>{x->min(), x->max(), y->min(), y->max()};
            QSignalSpy xs(x, &QValueAxis::rangeChanged), ys(y, &QValueAxis::rangeChanged);
            for (int i = 0; i < 10; ++i) {
                plot->Render(); // Repeated refreshes of unchanged data must not reset/re-expand axes.
                view.SetTimeCursor(start+i);
                QTest::qWait(10);
            }
            QCOMPARE(chart->plotArea(), area);
            QCOMPARE((QList<double>{x->min(), x->max(), y->min(), y->max()}), bounds);
            QCOMPARE(xs.count(), 0);
            QCOMPARE(ys.count(), 0);
        }
    }
}

void UiTests::spatialRangeUsesTimeAndRestoresHistory() {
    pat::FormatDefinition format;
    QString error;
    QVERIFY2(pat::LoadFormatFromJson(QString::fromUtf8(PAT_SOURCE_DIR)
                                     + "/samples/cp01_b3_navigation.json", format, error),
             qPrintable(error));
    QVector<pat::Series> source(static_cast<qsizetype>(format.signalFormats.size()));
    for (int signal = 0; signal < source.size(); ++signal) {
        for (int i = 0; i < 10; ++i)
            source[signal].samples.append(QPointF(i * 0.25, signal * 100.0 + i));
    }
    TrajectoryView view;
    view.ConfigureSignals(format);
    auto* plot = view.findChild<TrajectoryPlotWidget*>();
    QVERIFY(plot);
    auto* plot3D = view.AddPlot(TrajectoryDimension::ThreeD);
    view.SetDataSource(&source, pat::TrajectoryPairing::RecordOrder);
    view.SetTimeWindow(0.5, 1.0);
    auto* chart = plot->findChild<QChartView*>();
    QVERIFY(chart);
    QLineSeries* line = nullptr;
    for (auto* series : chart->chart()->series()) {
        if ((line = qobject_cast<QLineSeries*>(series))) break;
    }
    QVERIFY(line);
    auto* x = plot->findChild<QComboBox*>("trajectoryXCombo");
    QVERIFY(x);
    QCOMPARE(line->count(), 3);
    QCOMPARE(line->points().first().x(), x->currentData().toInt() * 100.0 + 2);
    QCOMPARE(line->points().last().x(), x->currentData().toInt() * 100.0 + 4);
    auto* status3D = plot3D->findChild<QLabel*>(
        QStringLiteral("trajectoryStatus_%1").arg(plot3D->PlotId()));
    QVERIFY(status3D);
    QVERIFY(status3D->text().contains(QStringLiteral("区间点 3")));
    QCOMPARE(plot->HistoryPointCount(), 10); // Filtering must not erase source history.
    view.SetTimeWindow(2.3, 2.4);
    QCOMPARE(line->count(), 0);
    view.SetTimeWindow(0, 2.25);
    QCOMPARE(line->count(), 10);
    QCOMPARE(source.first().samples.size(), 10);
    // Timestamp-based mixed logs use the same interval semantics.
    view.SetDataSource(&source, pat::TrajectoryPairing::OfflineTimestamp);
    view.SetTimeWindow(0.5, 1.0);
    QCOMPARE(line->count(), 3);
}

void UiTests::liveChartsLimitVisibleWork() {
    QVector<pat::Series> source(9);
    QVector<DisplayGroup> groups;
    for (int signal = 0; signal < source.size(); ++signal) {
        source[signal].name = QStringLiteral("信号%1").arg(signal);
        groups.append({{signal}, source[signal].name, QString(), false});
        for (int sample = 0; sample < 4000; ++sample) {
            const double value = signal == 0 && sample == 0 ? 1e7 : double((sample + signal) % 20);
            source[signal].samples.append(QPointF(sample, value));
        }
    }
    ChartArea area;
    area.resize(800, 600);
    area.SetSeries(&source);
    area.SetDisplayGroups(groups);
    pat::SeriesStatistics stats;
    stats.maxX = 3999;
    stats.minStep = 1;
    stats.hasRange = true;
    area.SetStatistics(stats);
    area.RefreshCharts();
    area.show();
    QTest::qWait(30);
    area.RefreshLiveData(true);

    const auto views = area.findChildren<SignalChartView*>();
    QCOMPARE(views.size(), 9);
    for (auto* view : views) {
        QVERIFY(view->renderHints().testFlag(QPainter::Antialiasing));
        auto* yAxis = qobject_cast<QValueAxis*>(view->chart()->axes(Qt::Vertical).first());
        QVERIFY(yAxis);
        QVERIFY(yAxis->max() < 100.0);
        auto* line = qobject_cast<QLineSeries*>(view->chart()->series().first());
        QVERIFY(line);
        const int widthLimit = std::max(200, int(view->chart()->plotArea().width() * 1.5));
        QVERIFY(line->points().size() <= widthLimit + 2);
    }
}

void UiTests::axisLabelsDistinguishSmallDeltas() {
    QVector<pat::Series> source(1);
    source[0].name = QStringLiteral("精密值");
    source[0].samples = {{0, 1000000.0}, {1, 1000000.1}};
    SignalChartView view;
    view.Configure(QStringLiteral("精密值"), QString(), QStringLiteral("采样序号"), false,
                   {QColor(Qt::cyan)}, {0}, {source[0].samples}, &source,
                   1000000.0, 1000000.1, 0.0, 1.0, 0);
    auto* axis = dynamic_cast<CompactValueAxis*>(view.chart()->axes(Qt::Vertical).first());
    QVERIFY(axis);
    QVERIFY(!axis->Annotation().isEmpty());
    for (const auto& range : {QPair<double,double>{1e6, 1e6 + 0.1}, {1e12, 1e12 + 0.01},
                             {-1e-8, 1e-8}, {-1e20, -1e19}, {1e100, 2e100}, {0, 10}}) {
        view.SetYAxisRange(range.first, range.second);
        const auto labels = axis->categoriesLabels();
        QCOMPARE(labels.size(), 3);
        QCOMPARE(QSet<QString>(labels.begin(), labels.end()).size(), 3);
        for (const auto& label : labels) QVERIFY2(label.size() == 6, qPrintable(label));
        QCOMPARE(axis->min(), range.first);
        QCOMPARE(axis->max(), range.second);
        QVERIFY(view.YLabelWidth() <= QFontMetricsF(axis->labelsFont()).horizontalAdvance("000000") + 2);
    }
    // Tick text must not change raw data or cursor values.
    QCOMPARE(qobject_cast<QLineSeries*>(view.chart()->series().first())->points(), source[0].samples);
    view.SetYAxisRange(1e6, 1e6 + 0.1);
    view.SetCursorX(1.0);
    bool rawCursor = false;
    for (auto* item : view.chart()->scene()->items()) {
        auto* text = dynamic_cast<QGraphicsSimpleTextItem*>(item);
        if (text && text->text().contains("v:1000000.1000")) rawCursor = true;
    }
    QVERIFY(rawCursor);
}

void UiTests::incrementalMergesKeepAllSignals() {
    MainWindow window;
    QString error;
    const QString root = QString::fromUtf8(PAT_SOURCE_DIR);
    QVERIFY(window.formatDocument_.LoadFromFile(root + "/samples/cp01_b3_navigation.json", error));
    QVERIFY(window.dataSession_.Load(root + "/samples/cp01_b3_synthetic.hex",
                                    window.formatDocument_.Format(), error));
    window.BuildSignalTree();
    window.HandleMergeRequested({0, 1, 2});
    window.HandleMergeRequested({1, 3});
    QCOMPARE(window.displayGroupManager_.Groups().size(), 1);
    QCOMPARE(window.displayGroupManager_.Groups().first().signalIndices, QVector<int>({0,1,2,3}));
    window.HandleMergeRequested({4, 5});
    window.HandleMergeRequested({2, 5});
    QCOMPARE(window.displayGroupManager_.Groups().size(), 1);
    QCOMPARE(window.displayGroupManager_.Groups().first().signalIndices, QVector<int>({0,1,2,3,4,5}));
    const auto views = window.chartArea_->findChildren<SignalChartView*>();
    QCOMPARE(views.size(), 1);
    QCOMPARE(views.first()->chart()->series().size(), 6);
    window.HandleHideSignalsRequested({2});
    QCOMPARE(window.displayGroupManager_.Groups().size(), 1);
    QCOMPARE(window.displayGroupManager_.Groups().first().signalIndices, QVector<int>({0,1,3,4,5}));
}

void UiTests::groupedTreeDragUsesPayload() {
    class ExposedTree : public SignalTreeWidget { public: using SignalTreeWidget::mimeData; };
    ExposedTree source, target;
    source.setColumnCount(1); target.setColumnCount(1);
    QList<QTreeWidgetItem*> groups;
    for (int group = 0; group < 2; ++group) {
        auto* parent = new QTreeWidgetItem(&source, {QString::number(group)});
        parent->setData(0, SignalTreeWidget::ITEM_TYPE_ROLE, SignalTreeWidget::ITEM_TYPE_GROUP);
        groups.append(parent);
        for (int i = 0; i < 3; ++i) {
            auto* child = new QTreeWidgetItem(parent, {QString::number(group * 3 + i)});
            child->setData(0, SignalTreeWidget::ITEM_TYPE_ROLE, SignalTreeWidget::ITEM_TYPE_SIGNAL);
            child->setData(0, SignalTreeWidget::SIGNAL_INDEX_ROLE, group * 3 + i);
        }
    }
    auto* destination = new QTreeWidgetItem(&target, {"target"});
    destination->setData(0, SignalTreeWidget::ITEM_TYPE_ROLE, SignalTreeWidget::ITEM_TYPE_SIGNAL);
    destination->setData(0, SignalTreeWidget::SIGNAL_INDEX_ROLE, 6);
    target.resize(400, 300); target.show(); QTest::qWait(30);
    destination->setSelected(true); // Target selection is unrelated to dragged content.
    std::unique_ptr<QMimeData> mime(source.mimeData(groups));
    QSignalSpy merges(&target, &SignalTreeWidget::MergeRequested);
    const QPoint pos = target.visualItemRect(destination).center();
    QDragEnterEvent enter(pos, Qt::CopyAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(target.viewport(), &enter);
    QVERIFY(enter.isAccepted());
    QDropEvent drop(pos, Qt::CopyAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(target.viewport(), &drop);
    QVERIFY(drop.isAccepted());
    QCOMPARE(merges.size(), 1);
    QCOMPARE(merges.first().first().value<QVector<int>>(), QVector<int>({0,1,2,3,4,5,6}));
}

void UiTests::chartHeaderDropMergesUnlessShift() {
    QVector<pat::Series> source(1);
    source[0].samples = {{0,1}, {1,2}};
    SignalChartView view;
    view.resize(900, 300);
    view.Configure("target", {}, "s", false, {Qt::cyan}, {0}, {source[0].samples},
                   &source, 0, 3, 0, 1, 0);
    view.show(); QTest::qWait(30);
    QByteArray payload; QDataStream stream(&payload, QIODevice::WriteOnly); stream << 1;
    QMimeData mime; mime.setData(SignalChartView::CHART_REORDER_MIME, payload);
    QSignalSpy merged(&view, &SignalChartView::ChartMergeRequested);
    QSignalSpy reordered(&view, &SignalChartView::ReorderRequested);
    for (auto modifier : {Qt::NoModifier, Qt::ShiftModifier}) {
        const QPoint pos(100, 8);
        QDragEnterEvent enter(pos, Qt::MoveAction, &mime, Qt::LeftButton, modifier);
        QCoreApplication::sendEvent(view.viewport(), &enter);
        QVERIFY(enter.isAccepted());
        QDropEvent drop(pos, Qt::MoveAction, &mime, Qt::LeftButton, modifier);
        QCoreApplication::sendEvent(view.viewport(), &drop);
        QVERIFY(drop.isAccepted());
    }
    QCOMPARE(merged.size(), 1);
    QCOMPARE(reordered.size(), 1);

    QByteArray gripPayload;
    QDataStream gripStream(&gripPayload, QIODevice::WriteOnly);
    gripStream << 1 << true;
    mime.setData(SignalChartView::CHART_REORDER_MIME, gripPayload);
    const QPoint pos(100, 8);
    QDragEnterEvent enter(pos, Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &enter);
    QDropEvent drop(pos, Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &drop);
    QVERIFY(drop.isAccepted());
    QCOMPARE(merged.size(), 1);
    QCOMPARE(reordered.size(), 2);

    ChartArea area;
    QVector<pat::Series> pair{source[0], source[0]};
    const QVector<DisplayGroup> groups{{{0}, "first", {}, false}, {{1}, "second", {}, false}};
    area.SetSeries(&pair);
    pat::SeriesStatistics statistics;
    statistics.maxX = 1;
    area.SetStatistics(statistics);
    area.SetDisplayGroups(groups);
    area.RefreshCharts();
    auto* splitter = area.findChild<QSplitter*>();
    QVERIFY(splitter);
    auto* first = qobject_cast<SignalChartView*>(splitter->widget(0));
    auto* second = qobject_cast<SignalChartView*>(splitter->widget(1));
    QVERIFY(first && second);
    const auto firstColor = first->chart()->plotAreaBackgroundBrush().color();
    emit first->ReorderRequested(0, 1);
    QCOMPARE(splitter->widget(0), second);
    QCOMPARE(splitter->widget(1), first);
    QCOMPARE(second->chart()->plotAreaBackgroundBrush().color(), firstColor);
    QVERIFY(first->chart()->plotAreaBackgroundBrush().color() != firstColor);
    area.SetDisplayGroups(groups);
    area.RefreshCharts();
    QCOMPARE(qobject_cast<SignalChartView*>(splitter->widget(0))->SeriesIndices(), QVector<int>{1});
}

QTEST_MAIN(UiTests)
#include "UiTests.moc"
