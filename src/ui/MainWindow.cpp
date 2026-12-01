#include "ui/MainWindow.h"

#include "ui/ChartArea.h"
#include "ui/MixedLoadController.h"
#include "ui/AboutDialog.h"
#include "ui/FormatEditorDialog.h"
#include "ui/SignalTreeController.h"
#include "ui/SignalTreeWidget.h"
#include "ui/SignalProcessingDialogs.h"
#include "ui/TrajectoryView.h"
#include "ui/TimeRangeControl.h"
#include "core/FrameExporter.h"
#include "core/PlotCsvExporter.h"
#include "core/InputReader.h"
#include "core/RecordDecoder.h"
#include "core/SerialFrameAssembler.h"
#include "core/UnifiedLogWriter.h"
#include "core/VmcLogReader.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QAbstractItemView>
#include <QComboBox>
#include <QCheckBox>
#include <QBuffer>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QFormLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStatusBar>
#include <QTableWidget>
#include <QTabWidget>
#include <QTabBar>
#include <QHBoxLayout>
#include <QSplitter>
#include <QSplitterHandle>
#include <QStringList>
#include <QThread>
#include <QVBoxLayout>
#include <QWidget>
#include <QTreeWidgetItem>
#include <QtConcurrent>
#ifdef PAT_ENABLE_SERIAL
#include <QSerialPortInfo>
#endif

#include <algorithm>
#include <atomic>
#include <limits>

namespace {

class SignalPaneSplitter final : public QSplitter {
public:
    explicit SignalPaneSplitter(QWidget* parent) : QSplitter(Qt::Horizontal, parent) {
        setObjectName("signalPaneSplitter");
        setHandleWidth(18);
    }
protected:
    QSplitterHandle* createHandle() override {
        auto* handle = new QSplitterHandle(Qt::Horizontal, this);
        auto* column = new QVBoxLayout(handle);
        column->setContentsMargins(1, 0, 1, 0);
        column->addStretch();
        auto* toggle = new QPushButton(QStringLiteral("◀"), handle);
        toggle->setObjectName("toggleSignalPane");
        toggle->setFixedSize(16, 112);
        toggle->setCursor(Qt::ArrowCursor);
        toggle->setToolTip(tr("收起信号区"));
        column->addWidget(toggle);
        column->addStretch();
        connect(toggle, &QPushButton::clicked, this, [this, savedWidth = 300]() mutable {
            const auto widths = sizes();
            if (widths.size() != 2) return;
            const int total = widths[0] + widths[1];
            if (widths[0] > 0) { savedWidth = widths[0]; setSizes({0, total}); }
            else setSizes({savedWidth, std::max(1, total - savedWidth)});
            UpdateToggle();
        });
        connect(this, &QSplitter::splitterMoved, toggle, [this] { UpdateToggle(); });
        return handle;
    }
private:
    void UpdateToggle() {
        const bool collapsed = !sizes().isEmpty() && sizes().first() == 0;
        for (auto* toggle : findChildren<QPushButton*>("toggleSignalPane")) {
            toggle->setText(collapsed ? QStringLiteral("▶") : QStringLiteral("◀"));
            toggle->setToolTip(collapsed ? tr("展开信号区") : tr("收起信号区"));
            toggle->setAccessibleName(toggle->toolTip());
        }
    }
};

bool UseIndexedFile(const QString& path, const pat::FormatDefinition& format) {
    if (format.IsIndexedMixed()) return true;
    if (!pat::IndexedMixedReader::SupportsFixedFile(path, format)) return false;
    const long double points = static_cast<long double>(QFileInfo(path).size())
        / format.recordSize * format.signalFormats.size();
    return points * sizeof(QPointF) > 64 * 1024 * 1024;
}

QString FileLeaf(const QString& path) {
    QFileInfo info(path);
    return info.fileName();
}

QString HumanBytes(quint64 bytes) {
    constexpr quint64 kKiB = 1024;
    constexpr quint64 kMiB = 1024 * kKiB;
    constexpr quint64 kGiB = 1024 * kMiB;
    if (bytes >= kGiB) return QStringLiteral("%1 GiB").arg(double(bytes) / kGiB, 0, 'f', 2);
    if (bytes >= kMiB) return QStringLiteral("%1 MiB").arg(double(bytes) / kMiB, 0, 'f', 1);
    if (bytes >= kKiB) return QStringLiteral("%1 KiB").arg(double(bytes) / kKiB, 0, 'f', 1);
    return QStringLiteral("%1 B").arg(bytes);
}

QString DefaultFormatTemplate() {
    return QStringLiteral(
        "{\n"
        "  \"record_size\": 16,\n"
        "  \"endianness\": \"little\",\n"
        "  \"time_unit\": \"s\",\n"
        "  \"signals\": [\n"
        "    {\n"
        "      \"name\": \"sig1\",\n"
        "      \"description\": \"\",\n"
        "      \"byte_offset\": 0,\n"
        "      \"value_type\": \"int16\",\n"
        "      \"scale\": 1.0,\n"
        "      \"bias\": 0.0,\n"
        "      \"time_scale\": 1.0,\n"
        "      \"time_unit\": \"s\",\n"
        "      \"unit\": \"\",\n"
        "      \"group\": \"\"\n"
        "    }\n"
        "  ],\n"
        "  \"groups\": [\n"
        "    {\n"
        "      \"path\": \"Group/SubGroup\",\n"
        "      \"description\": \"\"\n"
        "    }\n"
        "  ]\n"
        "}\n");
}

QString DefaultSerialTemplate() {
    return QStringLiteral(
        "{\n"
        "  \"schema_version\": 2,\n"
        "  \"template_id\": \"sensor_v1\",\n"
        "  \"record_size\": 4,\n"
        "  \"endianness\": \"little\",\n"
        "  \"framing\": {\"kind\": \"fixed_header\", \"header_hex\": \"AA55\", \"frame_length\": 4},\n"
        "  \"signals\": [\n"
        "    {\"name\": \"温度\", \"byte_offset\": 2, \"value_type\": \"int16\",\n"
        "     \"scale\": 0.1, \"bias\": -40.0, \"unit\": \"°C\",\n"
        "     \"description\": \"探头温度\"}\n"
        "  ]\n"
        "}\n");
}

}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    SetupUi();
    mixedLoader_ = new MixedLoadController(this);
    connect(mixedLoader_, &MixedLoadController::Loaded, this,
            [this](const pat::MixedDataSession& session) {
        if (!mixedMode_ || liveMode_ || session.Revision() != mixedDataSession_.Revision()) return;
        mixedDataSession_ = session;
        seriesProcessing_.SetDerivedSamples(session.Relations());
        if (chartArea_) {
            chartArea_->SetStatistics(session.Statistics());
            chartArea_->SetSeries(&mixedDataSession_.Series());
            chartArea_->SetDerivedSeries(&seriesProcessing_.DerivedSeries());
            chartArea_->RefreshData();
        }
        if (trajectoryView_ && dataViewTabs_->currentIndex() == 1) {
            trajectoryView_->SetDisplayTransforms(seriesProcessing_.Transforms());
            trajectoryView_->SetDataSource(&mixedDataSession_.Series(), pat::TrajectoryPairing::OfflineTimestamp);
        }
        const auto& read = session.LastRead();
        UpdateStatus(tr("已读取 %1 个块、处理 %2 条记录；%3 个显示点%4")
            .arg(read.readChunks).arg(read.decodedRecords).arg(read.retainedPoints)
            .arg(read.reduced ? tr("（概览，放大可读取局部细节）") : tr("（当前范围原始采样）")));
    });
    connect(mixedLoader_, &MixedLoadController::Failed, this, [this](const QString& error) {
        UpdateStatus(tr("日志读取失败：%1").arg(error));
    });
}

MainWindow::~MainWindow() {
    delete mixedLoader_;
    mixedLoader_ = nullptr;
#ifdef PAT_ENABLE_SERIAL
    if (serialThread_ && serialThread_->isRunning()) {
        if (captureRunning_ && serialWorker_) {
            QMetaObject::invokeMethod(serialWorker_, "Stop", Qt::BlockingQueuedConnection);
        }
        serialThread_->quit();
        serialThread_->wait();
    }
#endif
}

void MainWindow::SetupUi() {
    setWindowTitle(tr("ParamAnalysisTool"));
    resize(1280, 800);

    auto* openFormatAction = new QAction(tr("打开格式..."), this);
    auto* newFormatAction = new QAction(tr("新建格式..."), this);
    auto* newSerialFormatAction = new QAction(tr("新建串口模板..."), this);
    auto* editFormatAction = new QAction(tr("编辑格式..."), this);
    auto* saveFormatAction = new QAction(tr("保存格式"), this);
    auto* saveAsFormatAction = new QAction(tr("格式另存为..."), this);
    auto* openDataAction = new QAction(tr("打开数据..."), this);
    auto* importVmcAction = new QAction(tr("导入混合日志..."), this);
    importVmcAction->setObjectName(QStringLiteral("importVmcLogAction"));
    auto* exportFramesAction = new QAction(tr("导出原始帧..."), this);
    auto* previewFrameAction = new QAction(tr("预览帧解码..."), this);
    auto* setMaxPointsAction = new QAction(tr("设置最大显示点数..."), this);
    auto* exitAction = new QAction(tr("退出"), this);

    connect(openFormatAction, &QAction::triggered, this, &MainWindow::OpenFormatFile);
    connect(newFormatAction, &QAction::triggered, this, &MainWindow::NewFormatFile);
    connect(newSerialFormatAction, &QAction::triggered, this, &MainWindow::NewSerialFormatFile);
    connect(editFormatAction, &QAction::triggered, this, &MainWindow::EditFormatFile);
    connect(saveFormatAction, &QAction::triggered, this, &MainWindow::SaveFormatFile);
    connect(saveAsFormatAction, &QAction::triggered, this, &MainWindow::SaveFormatFileAs);
    connect(openDataAction, &QAction::triggered, this, &MainWindow::OpenDataFile);
    connect(importVmcAction, &QAction::triggered, this, &MainWindow::ImportVmcLog);
    connect(exportFramesAction, &QAction::triggered, this, &MainWindow::ExportRawFrames);
    connect(previewFrameAction, &QAction::triggered, this, &MainWindow::PreviewFrame);
    connect(setMaxPointsAction, &QAction::triggered, this, &MainWindow::SetMaxVisiblePoints);
    connect(exitAction, &QAction::triggered, this, &MainWindow::close);

    auto* fileMenu = menuBar()->addMenu(tr("文件"));
    fileMenu->addAction(newFormatAction);
    fileMenu->addAction(newSerialFormatAction);
    fileMenu->addAction(openFormatAction);
    fileMenu->addAction(editFormatAction);
    fileMenu->addAction(saveFormatAction);
    fileMenu->addAction(saveAsFormatAction);
    fileMenu->addAction(openDataAction);
    fileMenu->addAction(importVmcAction);
    fileMenu->addAction(exportFramesAction);
    fileMenu->addAction(previewFrameAction);
    fileMenu->addAction(setMaxPointsAction);
    fileMenu->addSeparator();
    fileMenu->addAction(exitAction);

    auto* analysisMenu = menuBar()->addMenu(tr("分析"));
    auto* differenceAction = analysisMenu->addAction(tr("信号运算…"));
    differenceAction->setObjectName(QStringLiteral("createDifferenceAction"));
    connect(differenceAction, &QAction::triggered, this, [this]() { ShowDifferenceDialog({}); });

    viewMenu_ = menuBar()->addMenu(tr("视图"));
    auto* memoryMenu = viewMenu_->addMenu(tr("大文件缓存预算"));
    auto* memoryGroup = new QActionGroup(this);
    memoryGroup->setExclusive(true);
    for (int mib : {64, 128, 256}) {
        auto* action = memoryMenu->addAction(tr("%1 MiB").arg(mib));
        action->setCheckable(true);
        action->setChecked(mib == 128);
        action->setObjectName(QStringLiteral("mixedCache_%1").arg(mib));
        memoryGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, mib]() {
            mixedDataSession_.SetCacheBudgetBytes(qsizetype(mib) * 1024 * 1024);
            RequestMixedSignalsForCurrentView();
        });
    }
    auto* themeMenu = viewMenu_->addMenu(tr("显示主题"));
    auto* themeGroup = new QActionGroup(this);
    themeGroup->setExclusive(true);
    for (AppThemeId id : AvailableThemeIds()) {
        auto* action = themeMenu->addAction(ThemeDisplayName(id));
        action->setCheckable(true);
        action->setData(ThemeKey(id));
        action->setObjectName(QStringLiteral("themeAction_%1").arg(ThemeKey(id)));
        themeGroup->addAction(action);
    }
    connect(themeGroup, &QActionGroup::triggered, this, [this](QAction* action) {
        if (action) ApplyTheme(ThemeIdFromKey(action->data().toString()));
    });

    auto* central = new QWidget(this);
    central->setObjectName(QStringLiteral("mainCentral"));
    auto* layout = new QHBoxLayout(central);
    layout->setContentsMargins(0, 0, 0, 0);

    auto* splitter = new SignalPaneSplitter(central);
    splitter->setChildrenCollapsible(false);

    auto* leftPane = new QWidget(splitter);
    leftPane->setObjectName(QStringLiteral("signalPane"));
    auto* leftLayout = new QVBoxLayout(leftPane);
    leftLayout->setContentsMargins(4, 4, 4, 4);
    auto* listLabel = new QLabel(tr("信号选择"), leftPane);
    signalTree_ = new SignalTreeWidget(leftPane);
    signalTree_->setObjectName(QStringLiteral("signalTree"));
    signalTree_->setColumnCount(3);
    signalTree_->setHeaderLabels({tr("信号"), tr("说明"), tr("采样轴")});
    signalTree_->setColumnWidth(0, 220);
    signalTree_->setColumnWidth(1, 180);
    signalTree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    signalTree_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(signalTree_, &QTreeWidget::itemChanged, this, &MainWindow::HandleSignalTreeItemChanged);
    connect(signalTree_, &QWidget::customContextMenuRequested, this, &MainWindow::ShowSignalTreeMenu);
    connect(signalTree_, &SignalTreeWidget::MergeRequested,
            this, &MainWindow::HandleMergeRequested);
    leftLayout->addWidget(listLabel);
    auto* differenceButton = new QPushButton(tr("信号运算…"), leftPane);
    differenceButton->setObjectName(QStringLiteral("createDifferenceButton"));
    connect(differenceButton, &QPushButton::clicked, differenceAction, &QAction::trigger);
    leftLayout->addWidget(differenceButton);

    auto* searchLabel = new QLabel(tr("搜索信号"), leftPane);
    searchLabel->setObjectName("signalSearchCaption");
    searchLabel->setWordWrap(true);
    signalSearchEdit_ = new QLineEdit(leftPane);
    signalSearchEdit_->setObjectName(QStringLiteral("signalSearchEdit"));
    signalSearchEdit_->setClearButtonEnabled(true);
    signalSearchEdit_->setPlaceholderText(tr("输入信号名、说明、分组或单位"));
    signalSearchResults_ = new SignalTreeWidget(leftPane);
    signalSearchResults_->setObjectName(QStringLiteral("signalSearchResults"));
    signalSearchResults_->setColumnCount(3);
    signalSearchResults_->setHeaderLabels({tr("搜索结果"), tr("分组"), tr("说明/单位")});
    signalSearchResults_->setColumnWidth(0, 200);
    signalSearchResults_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    signalSearchResults_->setContextMenuPolicy(Qt::CustomContextMenu);
    signalSearchResults_->setMinimumHeight(150);
    signalSearchResults_->hide();
    connect(signalSearchEdit_, &QLineEdit::textChanged,
            this, &MainWindow::UpdateSignalSearchResults);
    connect(signalSearchResults_, &QTreeWidget::itemChanged,
            this, &MainWindow::HandleSearchResultItemChanged);
    connect(signalSearchResults_, &QWidget::customContextMenuRequested,
            this, &MainWindow::ShowSearchResultsMenu);
    connect(signalSearchResults_, &SignalTreeWidget::MergeRequested,
            this, &MainWindow::HandleMergeRequested);
    leftLayout->addWidget(searchLabel);
    leftLayout->addWidget(signalSearchEdit_);
    leftLayout->addWidget(signalSearchResults_, /*stretch=*/1);
    leftLayout->addWidget(signalTree_, /*stretch=*/2);
    leftPane->setLayout(leftLayout);

    signalTreeController_ = std::make_unique<SignalTreeController>(signalTree_);

    auto* rightPane = new QWidget(splitter);
    rightPane->setObjectName(QStringLiteral("chartPane"));
    auto* rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(2, 2, 2, 2);
    rightLayout->setSpacing(2);
    auto* fileHeader = new QLabel(rightPane);
    fileHeader->setObjectName(QStringLiteral("currentFileHeader"));
    fileHeader->setText(tr("尚未打开格式或数据文件"));
    fileHeader->setTextFormat(Qt::PlainText);
    fileHeader->setMinimumWidth(0);
    fileHeader->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    rightLayout->addWidget(fileHeader);
#ifdef PAT_ENABLE_QT_CHARTS
    auto* viewSwitcher = new QTabBar(rightPane);
    viewSwitcher->setObjectName(QStringLiteral("dataViewSwitcher"));
    viewSwitcher->setAccessibleName(tr("数据视图"));
    viewSwitcher->setExpanding(false);
    viewSwitcher->setDrawBase(false);
    timeRangeControl_ = new TimeRangeControl(rightPane, viewSwitcher);
    rightLayout->addWidget(timeRangeControl_);
    dataViewTabs_ = new QTabWidget(rightPane);
    dataViewTabs_->setObjectName(QStringLiteral("dataViewTabs"));
    chartArea_ = new ChartArea(dataViewTabs_);
    connect(chartArea_, &ChartArea::OpenFormatRequested, this, &MainWindow::OpenFormatFile);
    connect(chartArea_, &ChartArea::OpenDataRequested, this, &MainWindow::OpenDataFile);
    connect(chartArea_, &ChartArea::ImportMixedRequested, this, &MainWindow::ImportVmcLog);
    connect(timeRangeControl_, &TimeRangeControl::RangeSelected, this,
            [this](double minX, double maxX) {
        if (!liveMode_ && HasOfflineData()) chartArea_->SetVisibleRange(minX, maxX);
    });
    connect(chartArea_, &ChartArea::VisibleRangeChanged, this, [this](double minX, double maxX) {
        if (liveMode_) return;
        mixedWindow_ = {minX, maxX};
        timeRangeControl_->SetSelection(minX, maxX);
        if (trajectoryView_) trajectoryView_->SetTimeWindow(minX, maxX);
        if (mixedMode_ && !liveMode_) {
            RequestMixedSignalsForCurrentView();
        }
    });
    connect(chartArea_, &ChartArea::SignalsDropped, this, &MainWindow::HandleSignalsDropped);
    connect(chartArea_, &ChartArea::MergeRequested, this, &MainWindow::HandleMergeRequested);
    connect(chartArea_, &ChartArea::ReorderRequested, this, &MainWindow::HandleReorderRequested);
    connect(chartArea_, &ChartArea::HideSignalsRequested, this, &MainWindow::HandleHideSignalsRequested);
    connect(chartArea_, &ChartArea::ExportSamplesRequested, this, &MainWindow::ExportPlotSamples, Qt::QueuedConnection);
    connect(chartArea_, &ChartArea::ClearAllDisplaysRequested, this, &MainWindow::ClearDisplayedSignals, Qt::QueuedConnection);
    connect(chartArea_, &ChartArea::SplitRequested, this, &MainWindow::HandleSplitRequested);
    connect(chartArea_, &ChartArea::TransformRequested, this, &MainWindow::ShowSignalTransformDialog);
    trajectoryView_ = new TrajectoryView(dataViewTabs_);
    connect(trajectoryView_, &TrajectoryView::ExportSamplesRequested, this, &MainWindow::ExportPlotSamples, Qt::QueuedConnection);
    connect(trajectoryView_, &TrajectoryView::ClearAllDisplaysRequested, this, &MainWindow::ClearDisplayedSignals, Qt::QueuedConnection);
    connect(timeRangeControl_, &TimeRangeControl::CursorMoved, chartArea_, &ChartArea::HandleCursorMoved);
    connect(timeRangeControl_, &TimeRangeControl::CursorLeft, chartArea_, &ChartArea::HandleCursorLeft);
    connect(chartArea_, &ChartArea::TimeCursorMoved, trajectoryView_, &TrajectoryView::SetTimeCursor);
    connect(chartArea_, &ChartArea::TimeCursorLeft, trajectoryView_, &TrajectoryView::ClearTimeCursor);
    connect(trajectoryView_, &TrajectoryView::SignalsChanged, this, [this]() {
        if (mixedMode_ && !liveMode_) RequestMixedSignalsForCurrentView();
    });
    dataViewTabs_->addTab(chartArea_, tr("时序曲线"));
    dataViewTabs_->addTab(trajectoryView_, tr("二维/三维轨迹"));
    for (int i = 0; i < dataViewTabs_->count(); ++i) viewSwitcher->addTab(dataViewTabs_->tabText(i));
    dataViewTabs_->tabBar()->hide();
    connect(viewSwitcher, &QTabBar::currentChanged, dataViewTabs_, &QTabWidget::setCurrentIndex);
    connect(dataViewTabs_, &QTabWidget::currentChanged, viewSwitcher, &QTabBar::setCurrentIndex);
    connect(dataViewTabs_, &QTabWidget::currentChanged, this, [this](int index) {
        if (!mixedMode_ || liveMode_) return;
        if (index != 1) trajectoryView_->SetDataSource(nullptr, pat::TrajectoryPairing::OfflineTimestamp);
        RequestMixedSignalsForCurrentView();
    });
    rightLayout->addWidget(dataViewTabs_, /*stretch=*/1);
#ifdef PAT_ENABLE_SERIAL
    connect(dataViewTabs_, &QTabWidget::currentChanged, this, [this](int index) {
        if (index != 0 || !liveMode_ || displayPaused_ || !liveSession_.HasData()) return;
        liveSession_.UpdateStatistics();
        chartArea_->SetStatistics(liveSession_.Statistics());
        chartArea_->RefreshLiveData(followLatestCheck_->isChecked());
    });
#endif
#else
    auto* placeholder = new QLabel(tr("Qt Charts 未启用，无法显示曲线"), this);
    placeholder->setAlignment(Qt::AlignCenter);
    rightLayout->addWidget(placeholder, /*stretch=*/1);
#endif

    statusLabel_ = new QLabel(tr("请打开格式和数据，或直接导入混合日志"), this);
    rightLayout->addWidget(statusLabel_);
#ifdef PAT_ENABLE_SERIAL
    captureStatsLabel_ = new QLabel(tr("串口：未采集"), this);
    captureStatsLabel_->setObjectName(QStringLiteral("captureStatsLabel"));
    rightLayout->addWidget(captureStatsLabel_);
#endif
    rightPane->setLayout(rightLayout);

    splitter->addWidget(leftPane);
    splitter->addWidget(rightPane);
    splitter->setCollapsible(0, true);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 3);
    splitter->setSizes({300, 980});
    layout->addWidget(splitter);

    setCentralWidget(central);
#ifdef PAT_ENABLE_SERIAL
    SetupSerialDock();
#endif
    auto* helpMenu = menuBar()->addMenu(tr("帮助"));
    helpMenu->addAction(tr("版本信息..."), this, &MainWindow::ShowVersionInfo);
    helpMenu->addAction(tr("更新日志..."), this, &MainWindow::ShowChangelog);
    QSettings settings(QStringLiteral("PAT"), QStringLiteral("PAT"));
    ApplyTheme(ThemeIdFromKey(settings.value(QStringLiteral("appearance/theme"),
                                               ThemeKey(AppThemeId::IndoorDark)).toString()),
               false);
    statusBar()->showMessage(tr("就绪"));
}

void MainWindow::ApplyTheme(AppThemeId id, bool persist) {
    currentThemeId_ = id;
    const auto& theme = ThemeFor(id);
    setStyleSheet(BuildApplicationStyleSheet(theme));
    if (chartArea_) chartArea_->SetTheme(theme);
    if (trajectoryView_) trajectoryView_->SetTheme(theme);
    if (timeRangeControl_) timeRangeControl_->SetTheme(theme);
    if (viewMenu_) {
        const auto actions = viewMenu_->findChildren<QAction*>();
        for (auto* action : actions) {
            if (action && action->objectName().startsWith(QStringLiteral("themeAction_"))) {
                action->setChecked(action->data().toString() == ThemeKey(id));
            }
        }
    }
    if (persist) {
        QSettings settings(QStringLiteral("PAT"), QStringLiteral("PAT"));
        settings.setValue(QStringLiteral("appearance/theme"), ThemeKey(id));
        statusBar()->showMessage(tr("已切换为%1主题").arg(ThemeDisplayName(id)), 3000);
    }
}

void MainWindow::ShowVersionInfo() {
    if (!infoDialog_) infoDialog_ = new AboutDialog(this);
    infoDialog_->SelectPage(AboutDialog::Page::Version);
    infoDialog_->show();
    infoDialog_->raise();
    infoDialog_->activateWindow();
}

void MainWindow::ShowChangelog() {
    if (!infoDialog_) infoDialog_ = new AboutDialog(this);
    infoDialog_->SelectPage(AboutDialog::Page::Changelog);
    infoDialog_->show();
    infoDialog_->raise();
    infoDialog_->activateWindow();
}

void MainWindow::OpenFormatFile() {
#ifdef PAT_ENABLE_SERIAL
    if (captureRunning_) {
        QMessageBox::information(this, tr("提示"), tr("请先停止串口采集，再切换格式"));
        return;
    }
#endif
    const QString path = QFileDialog::getOpenFileName(this,
                                                      tr("选择格式文件"),
                                                      QString(),
                                                      tr("JSON (*.json);;所有文件 (*)"));
    if (path.isEmpty()) return;

    const QString previousPath = mixedMode_
        ? (formatDocument_.Format().IsIndexedMixed() ? QString() : mixedDataSession_.Path())
        : dataSession_.Path();
    QString error;
    if (!formatDocument_.LoadFromFile(path, error)) {
        QMessageBox::warning(this, tr("格式加载失败"), error);
        return;
    }

    if (formatDocument_.Format().IsIndexedMixed()) {
        dataSession_.Clear();
        mixedDataSession_.Clear();
        mixedMode_ = false;
        const QString dataFile = formatDocument_.Format().dataFile;
        if (!dataFile.isEmpty()) {
            const QString candidate = QFileInfo(path).dir().filePath(dataFile);
            if (QFileInfo::exists(candidate)) {
                if (!mixedDataSession_.Open(candidate, formatDocument_.Format(), error)) {
                    QMessageBox::warning(this, tr("统一日志加载失败"), error);
                } else {
                    mixedMode_ = true;
                }
            }
        }
    } else {
        mixedDataSession_.Clear();
        dataSession_.Clear();
        mixedMode_ = false;
        if (!previousPath.isEmpty()) {
            const bool indexed = UseIndexedFile(previousPath, formatDocument_.Format());
            const bool opened = indexed
                ? mixedDataSession_.Open(previousPath, formatDocument_.Format(), error)
                : dataSession_.Load(previousPath, formatDocument_.Format(), error);
            if (opened) mixedMode_ = indexed;
            else QMessageBox::warning(this, tr("重解析失败"), error);
        }
    }

    displayGroupManager_.Clear();
    liveMode_ = false;
#ifdef PAT_ENABLE_SERIAL
    liveChartsInitialized_ = false;
#endif
    mixedWindow_ = {};
    if (chartArea_) chartArea_->ResetSessionView();
    BuildSignalTree();
    if (chartArea_) chartArea_->SetTimeUnit(formatDocument_.Format().timeAxisUnit);

    UpdateCharts();
    UpdateStatus(tr("格式已加载：%1，信号数：%2")
                     .arg(FileLeaf(path))
                     .arg(static_cast<int>(formatDocument_.Format().signalFormats.size())));
}

void MainWindow::OpenDataFile() {
#ifdef PAT_ENABLE_SERIAL
    if (captureRunning_) {
        QMessageBox::information(this, tr("提示"), tr("请先停止串口采集，再打开数据文件"));
        return;
    }
#endif
    if (!formatDocument_.HasFormat()) {
        QMessageBox::information(this, tr("提示"), tr("请先加载格式文件"));
        return;
    }

    QString initialPath;
    if (formatDocument_.Format().IsIndexedMixed()
        && !formatDocument_.Format().dataFile.isEmpty()
        && !formatDocument_.Path().isEmpty()) {
        initialPath = QFileInfo(formatDocument_.Path()).dir().filePath(
            formatDocument_.Format().dataFile);
    }
    const QString path = QFileDialog::getOpenFileName(this,
                                                      tr("选择数据文件"),
                                                      initialPath,
                                                      formatDocument_.Format().IsIndexedMixed()
                                                          ? tr("PAT 统一日志 (*.patbin *.bin);;所有文件 (*)")
                                                          : tr("数据文件 (*.bin *.dat *.txt *.log *.hex *.csv);;所有文件 (*)"));
    if (path.isEmpty()) return;

    QString error;
    if (UseIndexedFile(path, formatDocument_.Format())) {
        if (!mixedDataSession_.Open(path, formatDocument_.Format(), error)) {
            QMessageBox::warning(this, tr("解析失败"), error);
            return;
        }
        dataSession_.Clear();
        mixedMode_ = true;
    } else {
        if (!dataSession_.Load(path, formatDocument_.Format(), error)) {
            QMessageBox::warning(this, tr("解析失败"), error);
            return;
        }
        mixedDataSession_.Clear();
        mixedMode_ = false;
        seriesProcessing_.RebuildDerived(dataSession_.Series());
    }

    liveMode_ = false;
    if (trajectoryView_) {
        trajectoryView_->ResetSession();
        trajectoryView_->SetPaused(false);
    }
    mixedWindow_ = {};
    if (chartArea_) chartArea_->ResetSessionView();

#ifdef PAT_ENABLE_QT_CHARTS
    if (chartArea_) {
        chartArea_->SetStatistics(OfflineStatistics());
        chartArea_->SetSeries(&OfflineSeries());
        if (formatDocument_.Format().HasFraming()) {
            chartArea_->SetAxisTitle(tr("采样序号"));
        } else {
            chartArea_->SetTimeUnit(mixedMode_ ? mixedDataSession_.TimeUnit()
                                               : dataSession_.TimeUnit());
        }
    }
#endif

    UpdateCharts();

    const quint64 recordCount = mixedMode_ ? mixedDataSession_.RecordCount()
        : (dataSession_.Series().isEmpty() ? 0
                                           : quint64(dataSession_.Series().first().samples.size()));
    UpdateStatus(tr("解析完成：%1，记录数 %2").arg(FileLeaf(path)).arg(recordCount));
    signalTree_->collapseAll();
}

void MainWindow::ImportVmcLog() {
#ifdef PAT_ENABLE_SERIAL
    if (captureRunning_) {
        QMessageBox::information(this, tr("提示"), tr("请先停止串口采集，再导入日志"));
        return;
    }
#endif
    // Keep Qt's native-dialog preference: macOS and Windows use their system
    // file pickers, while headless/test platforms can fall back automatically.
    QFileDialog sourceDialog(this);
    sourceDialog.setObjectName(QStringLiteral("vmcSourceDialog"));
    sourceDialog.setWindowTitle(tr("选择一个或多个混合日志（HA/VMC、AOA）"));
    sourceDialog.setFileMode(QFileDialog::ExistingFiles);
    sourceDialog.setAcceptMode(QFileDialog::AcceptOpen);
    sourceDialog.setNameFilters({tr("混合日志 (*.bin *.log)"), tr("所有文件 (*)")});
    sourceDialog.setLabelText(QFileDialog::Accept, tr("扫描并导入"));
    QSettings settings;
    const QString previousDirectory = settings.value(
        QStringLiteral("vmcImport/lastDirectory")).toString();
    if (!previousDirectory.isEmpty() && QDir(previousDirectory).exists()) {
        sourceDialog.setDirectory(previousDirectory);
    }
    UpdateStatus(tr("请选择混合日志文件"));
    if (sourceDialog.exec() != QDialog::Accepted) {
        UpdateStatus(tr("已取消混合日志导入"));
        return;
    }
    const QStringList sources = sourceDialog.selectedFiles();
    if (sources.isEmpty()) return;
    settings.setValue(QStringLiteral("vmcImport/lastDirectory"),
                      QFileInfo(sources.first()).absolutePath());

    struct InspectionOutcome {
        bool ok = false;
        QVector<pat::VmcLogInspection> files;
        QString error;
    };
    auto scanCancelled = std::make_shared<std::atomic_bool>(false);
    QFutureWatcher<InspectionOutcome> scanWatcher;
    QProgressDialog scanProgress(tr("正在扫描日志结构和记录完整性..."), tr("取消"), 0, 0, this);
    scanProgress.setObjectName(QStringLiteral("vmcScanProgress"));
    scanProgress.setWindowTitle(tr("检查混合日志"));
    scanProgress.setWindowModality(Qt::WindowModal);
    scanProgress.setMinimumDuration(0);
    const auto scanCancelConnection = connect(&scanProgress, &QProgressDialog::canceled, this,
            [scanCancelled, &scanProgress]() {
        scanCancelled->store(true);
        scanProgress.setLabelText(QObject::tr("正在安全取消扫描..."));
    });
    QEventLoop scanLoop;
    connect(&scanWatcher, &QFutureWatcher<InspectionOutcome>::finished,
            &scanLoop, &QEventLoop::quit);
    scanWatcher.setFuture(QtConcurrent::run([sources, scanCancelled]() {
        InspectionOutcome outcome;
        pat::VmcLogReader reader;
        for (const QString& source : sources) {
            pat::VmcLogInspection inspection;
            if (!reader.Inspect(source, inspection, outcome.error,
                                [scanCancelled]() { return scanCancelled->load(); })) {
                return outcome;
            }
            outcome.files.append(std::move(inspection));
        }
        outcome.ok = true;
        return outcome;
    }));
    scanProgress.show();
    if (!scanWatcher.isFinished()) scanLoop.exec();
    // close() emits canceled(), even on successful programmatic completion.
    disconnect(scanCancelConnection);
    scanProgress.close();
    const InspectionOutcome inspected = scanWatcher.result();
    if (scanCancelled->load()) {
        UpdateStatus(tr("VMC 日志扫描已取消"));
        return;
    }
    if (!inspected.ok) {
        QMessageBox::warning(this, tr("日志检查失败"), inspected.error);
        return;
    }

    quint64 sourceBytes = 0;
    quint64 records = 0;
    quint64 routedRecords = 0;
    quint64 metadataRecords = 0;
    quint64 terminalBytes = 0;
    quint64 trailingBytes = 0;
    quint64 discardedRecords = 0;
    quint64 discardedBytes = 0;
    QStringList tailWarnings;
    quint64 estimatedOutputBytes = 0;
    int descriptors = 0;
    int fields = 0;
    int activeStreams = 0;
    for (qsizetype i = 0; i < inspected.files.size(); ++i) {
        const auto& inspection = inspected.files[i];
        if (inspection.summary.ambiguousRecords)
            tailWarnings.append(tr("%1：%2 条记录有多个候选来源，已归入“来源待定”。")
                .arg(FileLeaf(sources[i])).arg(inspection.summary.ambiguousRecords));
        sourceBytes += quint64(std::max<qint64>(0, inspection.sourceBytes));
        records += inspection.summary.recordCount;
        routedRecords += inspection.summary.routedRecordCount;
        metadataRecords += inspection.summary.metadataRecordCount;
        terminalBytes += inspection.summary.terminalMarkerBytes;
        trailingBytes += inspection.summary.trailingFillBytes;
        discardedRecords += inspection.summary.discardedTailRecords;
        discardedBytes += inspection.summary.discardedTailBytes;
        if (inspection.summary.skippedRegions > 0) {
            tailWarnings.append(tr("%1：异常区段 %2 处，跳过 %3 字节；%4")
                .arg(FileLeaf(sources[i])).arg(inspection.summary.skippedRegions).arg(inspection.summary.skippedBytes)
                .arg(!inspection.summary.faults.isEmpty() && !inspection.summary.faults.last().resumed
                    ? tr("尾部未能可靠恢复") : tr("已重新定位有效帧")));
        }
        if (inspection.summary.discardedTailRecords > 0) {
            tailWarnings.append(tr("%1：末尾残帧偏移 0x%2，忽略 %3 字节（含 FF 填充）")
                .arg(FileLeaf(sources[i]))
                .arg(inspection.summary.discardedTailOffset, 0, 16)
                .arg(inspection.summary.discardedTailBytes));
        }
        estimatedOutputBytes += inspection.estimatedConvertedDataBytes;
        descriptors += inspection.descriptorCount;
        fields += inspection.fieldCount;
        activeStreams += inspection.activeStreamCount;
    }

    QDialog inspectionDialog(this);
    inspectionDialog.setObjectName(QStringLiteral("vmcInspectionDialog"));
    inspectionDialog.setWindowTitle(tr("确认混合日志导入"));
    inspectionDialog.resize(600, 360);
    auto* inspectionLayout = new QVBoxLayout(&inspectionDialog);
    auto* summaryLabel = new QLabel(
        tr("已完成只读扫描。\n\n"
           "源文件：%1 个，共 %2\n"
           "描述项合计：%3 个（其中 %4 个有数据），字段项合计：%5 个\n"
           "正常记录：%6 条；可解析：%7 条；元数据：%8 条\n"
           "终止标记：%9 字节；尾部 FF：%10 字节\n"
           "预计 PAT 数据区：约 %11（另有少量索引和 JSON）")
            .arg(sources.size()).arg(HumanBytes(sourceBytes)).arg(descriptors)
            .arg(activeStreams).arg(fields).arg(records).arg(routedRecords)
            .arg(metadataRecords).arg(terminalBytes).arg(trailingBytes)
            .arg(HumanBytes(estimatedOutputBytes)),
        &inspectionDialog);
    summaryLabel->setWordWrap(true);
    summaryLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    inspectionLayout->addWidget(summaryLabel);
    if (!tailWarnings.isEmpty()) {
        auto* warning = new QLabel(tr("注意：末尾不完整记录 %1 条，共 %2 字节；其他故障见下方。\n%3\n"
                                     "跳过故障区段后继续转换可确认的完整记录，不补造数据、不修改原文件；故障报告写入输出 JSON。")
            .arg(discardedRecords).arg(discardedBytes).arg(tailWarnings.join('\n')), &inspectionDialog);
        warning->setObjectName(QStringLiteral("vmcTailWarning"));
        warning->setWordWrap(true);
        warning->setTextInteractionFlags(Qt::TextSelectableByMouse);
        inspectionLayout->addWidget(warning);
    }
    auto* timeForm = new QFormLayout();
    auto* timestampCombo = new QComboBox(&inspectionDialog);
    QStringList layouts;
    for (const auto& file : inspected.files) {
        const QString label = file.wireFormat == pat::MixedWireFormat::Aoa
            ? tr("AOA 毫秒") : tr("HA/VMC 纳秒");
        if (!layouts.contains(label)) layouts.append(label);
    }
    timestampCombo->addItem(tr("自动（%1 → 秒）").arg(layouts.join(" / ")), -1.0);
    timestampCombo->addItem(tr("纳秒 → 秒（HA/VMC 推荐）"), 1e-9);
    timestampCombo->addItem(tr("微秒 → 秒"), 1e-6);
    timestampCombo->addItem(tr("毫秒 → 秒"), 1e-3);
    timestampCombo->addItem(tr("秒"), 1.0);
    timestampCombo->addItem(tr("未知，保留原始 tick"), 0.0);
    timeForm->addRow(tr("原始时间戳："), timestampCombo);
    inspectionLayout->addLayout(timeForm);
    auto* hint = new QLabel(
        tr("自动按源文件的记录格式识别时间尺度。"
           "若导入其他来源且时间基准不确定，请选择保留原始 tick。"),
        &inspectionDialog);
    hint->setWordWrap(true);
    inspectionLayout->addWidget(hint);
    inspectionLayout->addStretch(1);
    auto* inspectionButtons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &inspectionDialog);
    inspectionButtons->button(QDialogButtonBox::Ok)->setText(tr("选择输出位置并转换"));
    connect(inspectionButtons, &QDialogButtonBox::accepted, &inspectionDialog, &QDialog::accept);
    connect(inspectionButtons, &QDialogButtonBox::rejected, &inspectionDialog, &QDialog::reject);
    inspectionLayout->addWidget(inspectionButtons);
    if (inspectionDialog.exec() != QDialog::Accepted) return;
    const double timestampScale = timestampCombo->currentData().toDouble();
    const QString timestampUnit = timestampScale > 0.0 ? QStringLiteral("s")
                                                        : QStringLiteral("tick");

    const QFileInfo first(sources.first());
    const QString suggested = first.dir().filePath(first.completeBaseName() + QStringLiteral("_pat.json"));
    QString jsonPath = QFileDialog::getSaveFileName(
        this, tr("保存统一日志配置"), suggested, tr("JSON (*.json)"));
    if (jsonPath.isEmpty()) return;
    if (QFileInfo(jsonPath).suffix().isEmpty()) jsonPath += QStringLiteral(".json");
    const QFileInfo jsonInfo(jsonPath);
    const QString binaryPath = jsonInfo.dir().filePath(jsonInfo.completeBaseName()
                                                        + QStringLiteral(".patbin"));
    if (QFileInfo::exists(binaryPath)) {
        const auto answer = QMessageBox::question(
            this, tr("覆盖统一日志"), tr("数据文件已存在：\n%1\n是否覆盖？").arg(binaryPath));
        if (answer != QMessageBox::Yes) return;
    }

    struct ConversionOutcome {
        bool ok = false;
        pat::UnifiedLogWriteResult result;
        QString error;
    };
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    QFutureWatcher<ConversionOutcome> watcher;
    QProgressDialog progress(tr("正在按流转换并建立索引..."), tr("取消"), 0, 0, this);
    progress.setWindowTitle(tr("导入混合日志"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    const auto cancelConnection = connect(&progress, &QProgressDialog::canceled, this, [cancelled, &progress]() {
        cancelled->store(true);
        progress.setLabelText(QObject::tr("正在安全取消转换..."));
    });
    QEventLoop loop;
    connect(&watcher, &QFutureWatcher<ConversionOutcome>::finished, &loop, &QEventLoop::quit);
    watcher.setFuture(QtConcurrent::run(
        [sources, binaryPath, jsonPath, timestampUnit, timestampScale, cancelled]() {
        ConversionOutcome outcome;
        pat::UnifiedLogWriteOptions options;
        options.timestampUnit = timestampUnit;
        options.automaticTimeScale = timestampScale < 0;
        options.timestampScale = std::max(0.0, timestampScale);
        options.isCancelled = [cancelled]() { return cancelled->load(); };
        pat::UnifiedLogWriter writer;
        outcome.ok = writer.ConvertVmcFiles(sources, binaryPath, jsonPath, options,
                                            outcome.result, outcome.error);
        return outcome;
    }));
    progress.show();
    if (!watcher.isFinished()) loop.exec();
    disconnect(cancelConnection);
    progress.close();
    const ConversionOutcome outcome = watcher.result();
    if (!outcome.ok) {
        if (!cancelled->load()) QMessageBox::warning(this, tr("导入失败"), outcome.error);
        else UpdateStatus(tr("VMC 日志转换已取消"));
        return;
    }

    QString error;
    pat::FormatDocument newDocument;
    pat::MixedDataSession newSession;
    if (!newDocument.LoadFromFile(jsonPath, error)
        || !newSession.Open(binaryPath, newDocument.Format(), error)) {
        QMessageBox::warning(this, tr("导入结果加载失败"), error);
        return;
    }
    formatDocument_ = std::move(newDocument);
    newSession.SetCacheBudgetBytes(mixedDataSession_.CacheBudgetBytes());
    mixedDataSession_ = std::move(newSession);
    dataSession_.Clear();
    mixedMode_ = true;
    liveMode_ = false;
    displayGroupManager_.Clear();
    mixedWindow_ = {};
    if (chartArea_) chartArea_->ResetSessionView();
    BuildSignalTree();
    UpdateCharts();
    UpdateStatus(tr("导入完成：%1 个流，%2 条记录，%3 个数据块，峰值写缓冲 %4 MiB%5%6")
                     .arg(outcome.result.streamCount)
                     .arg(outcome.result.routedRecordCount)
                     .arg(outcome.result.chunkCount)
                     .arg(double(outcome.result.peakBufferedBytes) / (1024.0 * 1024.0), 0, 'f', 1)
                     .arg(outcome.result.terminalMarkerBytes > 0
                              ? tr("；已识别日志终止标记") : QString())
                     .arg(outcome.result.discardedTailRecords > 0
                              ? tr("；已忽略末尾残帧 %1 条，%2 字节（含填充）")
                                    .arg(outcome.result.discardedTailRecords)
                                    .arg(outcome.result.discardedTailBytes) : QString()));
    if (outcome.result.skippedRegions > 0) {
        QMessageBox report(QMessageBox::Warning, tr("转换完成，部分故障数据已跳过"),
            tr("跳过 %1 处故障，共 %2 字节。原日志未修改。\n故障报告已保存在输出 JSON 的 source_segments / parse_fault_report 中。\n%3")
                .arg(outcome.result.skippedRegions).arg(outcome.result.skippedBytes).arg(jsonPath), QMessageBox::Ok, this);
        report.setDetailedText(outcome.result.faultReport.join('\n'));
        report.exec();
    }
}

void MainWindow::ExportPlotSamples(const QVector<int>& indices) {
    if (indices.isEmpty() || !formatDocument_.HasFormat() || !(liveMode_ ? liveSession_.HasData() : HasOfflineData())) {
        QMessageBox::information(this, tr("导出子图"), tr("当前子图没有可导出的数据。"));
        return;
    }
    const bool indexed = mixedMode_ && !liveMode_;
    const auto format = formatDocument_.Format();
    const auto processing = seriesProcessing_;
    const auto source = indexed ? QVector<pat::Series>{} : liveMode_ ? liveSession_.SeriesData() : dataSession_.Series();
    const auto input = indexed ? mixedDataSession_.Path() : dataSession_.Path();
    const auto templatePath = formatDocument_.Path();
    const bool live = liveMode_;
    const auto currentWindow = mixedWindow_;
    QInputDialog scope(this);
    scope.setWindowTitle(tr("导出子图"));
    scope.setLabelText(tr("时间范围"));
    scope.setComboBoxItems({tr("当前时间区间"), tr("全部可用数据")});
    if (live) scope.setTextValue(tr("全部可用数据"));
    if (scope.exec() != QDialog::Accepted) return;
    const auto window = !live && scope.textValue() == tr("当前时间区间")
        ? currentWindow : pat::MixedReadWindow{};
    QFileDialog save(this, tr("导出原始采样"));
    save.setAcceptMode(QFileDialog::AcceptSave);
    save.setNameFilter(tr("CSV (*.csv)"));
    save.setDefaultSuffix(QStringLiteral("csv"));
    save.selectFile(QStringLiteral("subplot.csv"));
    if (save.exec() != QDialog::Accepted || save.selectedFiles().isEmpty()) return;
    const QString output = save.selectedFiles().first();
    const auto existing = QFileInfo(output).canonicalFilePath();
    if (!existing.isEmpty() && (existing == QFileInfo(input).canonicalFilePath()
        || existing == QFileInfo(templatePath).canonicalFilePath())) {
        QMessageBox::warning(this, tr("导出失败"), tr("请选择与源数据和格式文件不同的路径。"));
        return;
    }

    struct Outcome {
        quint64 rows = 0;
        QString error;
        bool cancelled = false;
    };
    std::atomic_bool cancelled = false;
    QFutureWatcher<Outcome> watcher;
    QProgressDialog progress(tr("正在导出原始采样…"), tr("取消"), 0, 0, this);
    progress.setWindowModality(Qt::WindowModal);
    const auto cancelConnection = connect(&progress, &QProgressDialog::canceled, this,
                                          [&] { cancelled.store(true); });
    QEventLoop loop;
    connect(&watcher, &QFutureWatcher<Outcome>::finished, &loop, &QEventLoop::quit);
    watcher.setFuture(QtConcurrent::run([=, &cancelled]() mutable -> Outcome {
        QSaveFile file(output);
        if (!file.open(QIODevice::WriteOnly)) return {0, file.errorString()};
        QStringList headings, groupKeys, groupNames;
        QHash<int, int> columns;
        const auto& definitions = processing.DerivedDefinitions();
        const auto timeUnit = live || format.HasFraming() ? QStringLiteral("sample")
            : format.IsIndexedMixed() && !format.timestampScaleKnown ? QStringLiteral("tick")
            : format.timeAxisUnit;
        QVector<pat::MixedAlignment> graph;
        for (const auto& d : definitions) {
            graph.append({{d.leftSignal, d.rightSignal}, static_cast<int>(d.operation),
                          d.interpolate, d.holdPrevious, d.leftTransform, d.rightTransform, d.sparseTimeline});
        }
        QVector<int> raw, derived, ordered;
        for (int id : indices) {
            if (columns.contains(id)) continue;
            QString title, groupKey, groupName;
            if (id >= 0 && size_t(id) < format.signalFormats.size()) {
                const auto& field = format.signalFormats[size_t(id)];
                title = field.QualifiedDisplayName();
                groupName = field.groupPath;
                groupKey = QStringLiteral("group:") + groupName;
                if (format.IsIndexedMixed()) {
                    for (const auto& stream : format.streamFormats) {
                        if (id < stream.firstSignalIndex || id >= stream.firstSignalIndex + stream.signalCount) continue;
                        groupKey = QStringLiteral("stream:%1").arg(stream.streamId);
                        if (groupName.isEmpty()) groupName = stream.name;
                        break;
                    }
                }
                raw.append(id);
            } else if (id < 0 && id >= -definitions.size()) {
                const auto& d = definitions[pat::SeriesProcessing::DerivedStorageIndex(id)];
                title = d.title;
                groupName = tr("临时 #%1").arg(-id);
                groupKey = QStringLiteral("derived:%1").arg(id);
                derived.append(id);
            } else {
                continue;
            }
            columns.insert(id, headings.size());
            headings.append(title);
            groupKeys.append(groupKey);
            groupNames.append(groupName);
            ordered.append(id);
        }
        Outcome result;
        const auto abort = [&] { return cancelled.load(); };
        const auto produce = [&](const pat::IndexedMixedReader::SampleSink& append, QString& error) {
            const auto write = [&](int id, double x, double y, quint32 segment, quint64 tick) {
                return append(columns.value(id, -1), x, y, segment, tick);
            };
            if (indexed) {
                pat::IndexedMixedReader reader;
                if (!reader.Open(input, format, error)) return false;
                pat::MixedReadResult stats;
                if (!raw.isEmpty() && !reader.ReadSignals(raw, 0, stats, error, window, abort, write))
                    return false;
                for (int id : derived) {
                    QVector<pat::Series> unused;
                    if (!reader.ReadDerivedGraph(graph, 64 * 1024 * 1024, unused, stats,
                                                 error, window, abort, write, id)) return false;
                }
                return true;
            }
            auto calculation = processing;
            if (!derived.isEmpty()) calculation.RebuildDerived(source, false);
            for (int id : ordered) {
                if (id >= source.size()) continue;
                const auto& series = id >= 0 ? source[id] : calculation.DerivedSeries()[pat::SeriesProcessing::DerivedStorageIndex(id)];
                for (const auto& point : series.samples) {
                    if (abort()) return false;
                    if (point.x() >= window.minX && point.x() <= window.maxX
                        && !write(id, point.x(), point.y(), 0, 0)) return false;
                }
            }
            return true;
        };
        if (!pat::WritePlotCsv(file, headings, timeUnit, indexed && format.IsIndexedMixed(),
                              produce, result.rows, result.error, abort, groupKeys, groupNames)) {
            result.cancelled = abort();
            if (result.error.isEmpty() && !result.cancelled) result.error = tr("无法完成 CSV 导出。");
            return result;
        }
        if (abort()) {
            result.cancelled = true;
            return result;
        }
        if (!result.rows) return {0, tr("所选范围内没有可导出的采样。")};
        if (!file.commit()) {
            result.error = tr("写入 CSV 失败：%1").arg(file.errorString());
        }
        return result;
    }));
    progress.show();
    if (!watcher.isFinished()) loop.exec();
    // QProgressDialog::closeEvent emits canceled, including when the app closes it.
    disconnect(cancelConnection);
    progress.hide();
    const auto result = watcher.result();
    if (result.cancelled) UpdateStatus(tr("已取消导出"));
    else if (!result.error.isEmpty()) QMessageBox::warning(this, tr("导出失败"), result.error);
    else UpdateStatus(tr("已导出 %1 行到 %2").arg(result.rows).arg(output));
}

void MainWindow::ExportRawFrames() {
#ifdef PAT_ENABLE_SERIAL
    if (captureRunning_) {
        QMessageBox::information(this, tr("提示"), tr("请先停止串口采集，再导出日志中的原始帧"));
        return;
    }
#endif
    if (!formatDocument_.HasFormat() || !formatDocument_.Format().HasFraming()) {
        QMessageBox::information(this, tr("提示"), tr("请先加载带 framing 的协议模板"));
        return;
    }
    const QString input = QFileDialog::getOpenFileName(this, tr("选择原始数据或十六进制文本"),
                                                       dataSession_.Path(),
                                                       tr("数据文件 (*.bin *.dat *.txt *.log *.hex *.csv);;所有文件 (*)"));
    if (input.isEmpty()) return;
    QString selectedFilter;
    QString output = QFileDialog::getSaveFileName(this, tr("保存原始帧"),
                                                  input + QStringLiteral("_frames.txt"),
                                                  tr("TXT (*.txt);;CSV (*.csv)"), &selectedFilter);
    if (output.isEmpty()) return;
    if (QFileInfo(output).suffix().isEmpty()) {
        output += selectedFilter.contains(QStringLiteral("CSV"))
                      ? QStringLiteral(".csv") : QStringLiteral(".txt");
    }
    const QStringList categories = {tr("不分类"), tr("按模板"), tr("按完整帧"),
                                    tr("按指定字节"), tr("按解析字段")};
    bool accepted = false;
    const QString choice = QInputDialog::getItem(this, tr("帧归类"), tr("分类依据"),
                                                 categories, 0, false, &accepted);
    if (!accepted) return;
    pat::FrameExportOptions options;
    options.format = output.endsWith(QStringLiteral(".csv"), Qt::CaseInsensitive)
                         ? pat::FrameExportFormat::Csv : pat::FrameExportFormat::Text;
    const int categoryIndex = categories.indexOf(choice);
    if (categoryIndex == 1) options.category = pat::FrameCategory::Template;
    if (categoryIndex == 2) options.category = pat::FrameCategory::FullFrame;
    if (categoryIndex == 3) {
        options.category = pat::FrameCategory::ByteIndex;
        options.byteIndex = QInputDialog::getInt(this, tr("分类字节"), tr("字节位置（从 0 开始）"),
                                                 0, 0, formatDocument_.Format().recordSize - 1,
                                                 1, &accepted);
        if (!accepted) return;
    }
    if (categoryIndex == 4) {
        options.category = pat::FrameCategory::SignalValue;
        QStringList names;
        for (const auto& signal : formatDocument_.Format().signalFormats) {
            names.append(signal.QualifiedDisplayName());
        }
        const QString chosen = QInputDialog::getItem(this, tr("分类字段"), tr("信号"),
                                                     names, 0, false, &accepted);
        if (!accepted) return;
        options.signalIndex = names.indexOf(chosen);
    }
    pat::FrameExportResult result;
    QString error;
    if (!pat::ExportFrames(input, output, formatDocument_.Format(), options, result, error)) {
        QMessageBox::warning(this, tr("导出失败"), error);
        return;
    }
    UpdateStatus(tr("已导出 %1 帧；跳过 %2 字节、%3 个无效文本片段")
                     .arg(result.frameCount).arg(result.skippedBytes).arg(result.skippedTextTokens));
}

void MainWindow::PreviewFrame() {
    if (!formatDocument_.HasFormat()) {
        QMessageBox::information(this, tr("提示"), tr("请先加载协议模板"));
        return;
    }
    if (formatDocument_.Format().IsIndexedMixed()) {
        QMessageBox::information(this, tr("提示"),
                                 tr("统一混合日志按流和时间索引读取，不适用单个固定帧预览"));
        return;
    }
    bool accepted = false;
    const QString text = QInputDialog::getMultiLineText(this, tr("预览帧解码"),
                                                        tr("输入单帧十六进制字节"),
                                                        QString(), &accepted);
    if (!accepted) return;
    QBuffer input;
    input.setData(text.toUtf8());
    input.open(QIODevice::ReadOnly);
    QByteArray raw;
    QString error;
    pat::InputReadStats stats;
    const auto collect = [&raw](const QByteArray& bytes) {
        raw.append(bytes);
        return true;
    };
    if (!pat::ReadInputBytes(input, true, collect, stats, error)) {
        QMessageBox::warning(this, tr("预览失败"), error);
        return;
    }
    if (raw.size() != formatDocument_.Format().recordSize) {
        QMessageBox::warning(this, tr("预览失败"),
                             tr("输入 %1 字节，模板要求 %2 字节")
                                 .arg(raw.size()).arg(formatDocument_.Format().recordSize));
        return;
    }
    if (formatDocument_.Format().HasFraming()) {
        pat::SerialFrameAssembler assembler({formatDocument_.Format()});
        if (assembler.Feed(raw).size() != 1) {
            QMessageBox::warning(this, tr("预览失败"), tr("输入帧头或校验与模板不匹配"));
            return;
        }
    }
    pat::RecordDecoder decoder(formatDocument_.Format());
    QVector<double> values;
    if (!decoder.Decode(raw, values, error)) {
        QMessageBox::warning(this, tr("预览失败"), error);
        return;
    }
    QStringList rows;
    for (qsizetype i = 0; i < values.size(); ++i) {
        const auto& signal = formatDocument_.Format().signalFormats[static_cast<size_t>(i)];
        rows.append(QStringLiteral("%1 = %2 %3")
                        .arg(signal.QualifiedDisplayName(), QString::number(values[i], 'g', 17),
                             signal.unit));
    }
    QMessageBox::information(this, tr("解码预览"), rows.join('\n'));
}

void MainWindow::NewFormatFile() {
#ifdef PAT_ENABLE_SERIAL
    if (captureRunning_) {
        QMessageBox::information(this, tr("提示"), tr("请先停止串口采集，再新建格式"));
        return;
    }
#endif
    QString edited;
    FormatEditorDialog dialog(tr("新建格式"), DefaultFormatTemplate(), this);
    if (!dialog.Run(edited)) return;

    QString error;
    formatDocument_.Clear();
    if (!formatDocument_.LoadFromJsonText(edited, error)) {
        QMessageBox::warning(this, tr("格式不合法"), error);
        return;
    }

    displayGroupManager_.Clear();
    liveMode_ = false;
    dataSession_.Clear();
    mixedDataSession_.Clear();
    mixedMode_ = false;
    mixedWindow_ = {};
    if (chartArea_) chartArea_->ResetSessionView();
    BuildSignalTree();
    UpdateCharts();
    SaveFormatFileAs();
}

void MainWindow::NewSerialFormatFile() {
#ifdef PAT_ENABLE_SERIAL
    if (captureRunning_) {
        QMessageBox::information(this, tr("提示"), tr("请先停止串口采集，再新建模板"));
        return;
    }
#endif
    QString edited;
    FormatEditorDialog dialog(tr("新建串口模板"), DefaultSerialTemplate(), this);
    if (!dialog.Run(edited)) return;
    QString error;
    formatDocument_.Clear();
    if (!formatDocument_.LoadFromJsonText(edited, error)) {
        QMessageBox::warning(this, tr("模板不合法"), error);
        return;
    }
    dataSession_.Clear();
    mixedDataSession_.Clear();
    mixedMode_ = false;
    liveMode_ = false;
    displayGroupManager_.Clear();
    mixedWindow_ = {};
    if (chartArea_) chartArea_->ResetSessionView();
    BuildSignalTree();
    UpdateCharts();
    SaveFormatFileAs();
}

void MainWindow::EditFormatFile() {
#ifdef PAT_ENABLE_SERIAL
    if (captureRunning_) {
        QMessageBox::information(this, tr("提示"), tr("请先停止串口采集，再编辑格式"));
        return;
    }
#endif
    if (!formatDocument_.HasFormat()) {
        QMessageBox::information(this, tr("提示"), tr("请先打开一个格式文件"));
        return;
    }

    const QString previousDataPath = mixedMode_ && !formatDocument_.Format().IsIndexedMixed()
        ? mixedDataSession_.Path() : dataSession_.Path();
    const QString previousMixedPath = mixedDataSession_.Path();
    QString edited;
    FormatEditorDialog dialog(tr("编辑格式"), formatDocument_.JsonText(), this);
    if (!dialog.Run(edited)) return;

    QString error;
    if (!formatDocument_.LoadFromJsonText(edited, error)) {
        QMessageBox::warning(this, tr("格式应用失败"), error);
        return;
    }

    displayGroupManager_.Clear();
    liveMode_ = false;
    mixedWindow_ = {};
    if (chartArea_) chartArea_->ResetSessionView();
    BuildSignalTree();
    if (chartArea_) chartArea_->SetTimeUnit(formatDocument_.Format().timeAxisUnit);

    if (formatDocument_.Format().IsIndexedMixed()
        || (!previousMixedPath.isEmpty() && UseIndexedFile(previousMixedPath, formatDocument_.Format()))) {
        dataSession_.Clear();
        mixedMode_ = false;
        if (!previousMixedPath.isEmpty()
            && !mixedDataSession_.Open(previousMixedPath, formatDocument_.Format(), error)) {
            mixedDataSession_.Clear();
            QMessageBox::warning(this, tr("重解析失败"), error);
        } else if (!previousMixedPath.isEmpty()) {
            mixedMode_ = true;
        }
    } else {
        mixedDataSession_.Clear();
        mixedMode_ = false;
        if (!previousDataPath.isEmpty()
            && !dataSession_.Load(previousDataPath, formatDocument_.Format(), error)) {
            dataSession_.Clear();
            QMessageBox::warning(this, tr("重解析失败"), error);
        }
    }

    UpdateCharts();
    UpdateStatus(tr("格式已应用：%1").arg(formatDocument_.Path().isEmpty()
                                            ? tr("未命名格式")
                                            : FileLeaf(formatDocument_.Path())));
}

void MainWindow::SaveFormatFile() {
    if (!formatDocument_.HasFormat()) {
        QMessageBox::information(this, tr("提示"), tr("请先打开或新建格式"));
        return;
    }
    if (formatDocument_.Path().isEmpty()) {
        SaveFormatFileAs();
        return;
    }

    QString error;
    if (!formatDocument_.Save(error)) {
        QMessageBox::warning(this, tr("保存失败"), error);
        return;
    }
    UpdateStatus(tr("格式已保存：%1").arg(FileLeaf(formatDocument_.Path())));
}

void MainWindow::SaveFormatFileAs() {
    if (!formatDocument_.HasFormat()) {
        QMessageBox::information(this, tr("提示"), tr("请先打开或新建格式"));
        return;
    }

    const QString path = QFileDialog::getSaveFileName(this, tr("保存格式文件"), QString(), tr("JSON (*.json)"));
    if (path.isEmpty()) return;

    QString error;
    if (!formatDocument_.SaveAs(path, error)) {
        QMessageBox::warning(this, tr("保存失败"), error);
        return;
    }
    UpdateStatus(tr("格式已保存：%1").arg(FileLeaf(path)));
}

void MainWindow::SetMaxVisiblePoints() {
    const int value = QInputDialog::getInt(this,
                                          tr("最大显示点数"),
                                          tr("每条曲线最大绘制点数（用于大文件抽稀显示）"),
                                          maxVisiblePoints_,
                                          200,
                                          200000,
                                          100);
    if (value <= 0) return;
    maxVisiblePoints_ = value;
#ifdef PAT_ENABLE_QT_CHARTS
    if (chartArea_) chartArea_->SetMaxVisiblePoints(maxVisiblePoints_);
#endif
}

void MainWindow::HandleSignalTreeItemChanged(QTreeWidgetItem* item, int column) {
    if (signalTreeUpdating_) return;
    if (!signalTree_ || !signalTreeController_ || column != 0) {
        UpdateCharts();
        return;
    }

    signalTreeUpdating_ = true;
    QSignalBlocker blocker(signalTree_);

    const int type = item ? item->data(0, SignalTreeWidget::ITEM_TYPE_ROLE).toInt() : -1;
    if (type == SignalTreeWidget::ITEM_TYPE_GROUP && item) {
        const Qt::CheckState state = item->checkState(0);
        if (state != Qt::PartiallyChecked) {
            signalTreeController_->SetSignalsCheckedUnderItem(item, state);
        }
    }
    signalTreeController_->UpdateParentCheckStates(item);

    signalTreeUpdating_ = false;
    SyncSignalSearchChecks();
    UpdateCharts();
}

void MainWindow::UpdateFileHeader() {
    const QString formatPath = formatDocument_.Path();
    const QString dataPath = mixedMode_ ? mixedDataSession_.Path() : dataSession_.Path();
    setWindowTitle(tr("PAT — 格式：%1 — 数据：%2")
        .arg(formatPath.isEmpty() ? tr("未保存/未打开") : QFileInfo(formatPath).fileName(),
             liveMode_ ? tr("实时采集") : (dataPath.isEmpty() ? tr("未打开") : QFileInfo(dataPath).fileName())));
    if (auto* label = findChild<QLabel*>(QStringLiteral("currentFileHeader"))) {
        label->setText(windowTitle().mid(6));
        label->setToolTip(tr("格式：%1\n数据：%2").arg(formatPath, liveMode_ ? tr("实时采集") : dataPath));
    }
}

void MainWindow::UpdateCharts() {
    UpdateFileHeader();
#ifdef PAT_ENABLE_QT_CHARTS
    if (!chartArea_) return;
    const bool offlineAvailable = !liveMode_ && HasOfflineData();
    if (timeRangeControl_) {
        const QString unit = formatDocument_.Format().HasFraming()
            ? tr("采样序号") : (mixedMode_ ? mixedDataSession_.TimeUnit() : dataSession_.TimeUnit());
        timeRangeControl_->SetExtent(offlineAvailable ? OfflineStatistics().maxX : 0.0,
                                     unit.isEmpty() ? QStringLiteral("s") : unit, offlineAvailable);
        timeRangeControl_->SetSelection(mixedWindow_.minX, mixedWindow_.maxX);
    }
    if (trajectoryView_) {
        trajectoryView_->SetTimeWindow(liveMode_ ? 0.0 : mixedWindow_.minX,
            liveMode_ ? std::numeric_limits<double>::infinity() : mixedWindow_.maxX);
    }
    if (!liveMode_ && mixedMode_ && mixedDataSession_.HasData()) {
        RequestMixedSignalsForCurrentView();
    } else if (mixedLoader_) {
        mixedLoader_->Reset();
    }
    const bool hasData = liveMode_ ? liveSession_.HasData() : HasOfflineData();
    if (mixedMode_ && !liveMode_ && trajectoryView_ && dataViewTabs_->currentIndex() != 1)
        trajectoryView_->SetDataSource(nullptr, pat::TrajectoryPairing::OfflineTimestamp);
    if (trajectoryView_ && (!mixedMode_ || liveMode_
        || (dataViewTabs_->currentIndex() == 1 && !mixedLoader_->Busy()))) {
        trajectoryView_->SetDisplayTransforms(seriesProcessing_.Transforms());
        trajectoryView_->SetDataSource(liveMode_ ? &liveSession_.SeriesData()
                                                 : &OfflineSeries(),
                                       liveMode_ ? pat::TrajectoryPairing::SampleIndex
                                                 : (mixedMode_ ? pat::TrajectoryPairing::OfflineTimestamp
                                                               : pat::TrajectoryPairing::RecordOrder));
    }
    // Framed signals can show empty axes before capture and while waiting for a valid frame.
    if (!formatDocument_.HasFormat()
        || (!liveMode_ && !hasData && !formatDocument_.Format().HasFraming())) {
        chartArea_->SetDisplayGroups({});
        chartArea_->RefreshCharts();
        return;
    }

    const QVector<int> checked = signalTreeController_->CollectCheckedSignalIndices();
    displayGroupManager_.UpdateGroups(checked, formatDocument_.Format());
    QVector<DisplayGroup> groups = displayGroupManager_.Groups();
    const auto& definitions = seriesProcessing_.DerivedDefinitions();
    for (int i = 0; i < definitions.size(); ++i) {
        const auto& definition = definitions[i];
        if (!definition.visible) continue;
        groups.append({{pat::SeriesProcessing::DerivedDisplayIndex(i)},
                       tr("临时 #%1 · %2").arg(i + 1).arg(definition.title), definition.unit, false});
    }
    chartArea_->SetDisplayGroups(groups);
    chartArea_->SetDerivedSeries(&seriesProcessing_.DerivedSeries());
    chartArea_->SetDisplayTransforms(seriesProcessing_.Transforms());
    if (liveMode_) {
        chartArea_->SetStatistics(liveSession_.Statistics());
        chartArea_->SetSeries(&liveSession_.SeriesData());
        chartArea_->SetAxisTitle(tr("采样序号"));
    } else {
        chartArea_->SetStatistics(OfflineStatistics());
        chartArea_->SetSeries(&OfflineSeries());
        if (formatDocument_.Format().HasFraming()) chartArea_->SetAxisTitle(tr("采样序号"));
        else chartArea_->SetTimeUnit(mixedMode_ ? mixedDataSession_.TimeUnit()
                                               : dataSession_.TimeUnit());
    }
    chartArea_->SetMaxVisiblePoints(maxVisiblePoints_);
    chartArea_->RefreshCharts();
#else
#endif
}

const QVector<pat::Series>& MainWindow::OfflineSeries() const {
    return mixedMode_ ? mixedDataSession_.Series() : dataSession_.Series();
}

const pat::SeriesStatistics& MainWindow::OfflineStatistics() const {
    return mixedMode_ ? mixedDataSession_.Statistics() : dataSession_.Statistics();
}

bool MainWindow::HasOfflineData() const {
    return mixedMode_ ? mixedDataSession_.HasData() : dataSession_.HasData();
}

void MainWindow::RequestMixedSignalsForCurrentView() {
    if (!mixedLoader_ || !mixedMode_ || !mixedDataSession_.HasData()) return;
    const bool spatial = dataViewTabs_ && dataViewTabs_->currentIndex() == 1;
    QVector<int> required;
    QVector<pat::MixedAlignment> alignments;
    if (spatial && trajectoryView_) {
        for (const auto& group : trajectoryView_->SelectedSignalGroups()) alignments.append({group, -1, false, false, {}, {}});
    } else {
        if (signalTreeController_) required = signalTreeController_->CollectCheckedSignalIndices();
        for (const auto& definition : seriesProcessing_.DerivedDefinitions()) {
            alignments.append({{definition.leftSignal, definition.rightSignal},
                static_cast<int>(definition.operation), definition.interpolate, definition.holdPrevious,
                definition.leftTransform, definition.rightTransform, definition.sparseTimeline});
        }
    }
    mixedLoader_->Request(mixedDataSession_, required, mixedWindow_, alignments);
}

void MainWindow::UpdateStatus(const QString& text) {
    UpdateFileHeader();
    if (statusLabel_) statusLabel_->setText(text);
    statusBar()->showMessage(text, 5000);
}

void MainWindow::BuildSignalTree() {
    if (!signalTreeController_) return;
    signalTreeController_->Build(formatDocument_.Format(),
        mixedMode_ ? mixedDataSession_.SignalsWithoutRecords() : QSet<int>{});
    seriesProcessing_.Reset(formatDocument_.Format());
    UpdateSignalSearchResults(signalSearchEdit_ ? signalSearchEdit_->text() : QString());
    if (trajectoryView_) {
        trajectoryView_->SetPaused(false);
        trajectoryView_->ConfigureSignals(formatDocument_.Format());
    }
}

void MainWindow::ShowSignalTreeMenu(const QPoint& pos) {
    if (!signalTreeController_ || !signalTree_ || !formatDocument_.HasFormat()) return;
    const QTreeWidgetItem* clickedItem = signalTree_->itemAt(pos);
    QVector<int> targetIndices;
    bool hasGroupContext = false;

    if (clickedItem) {
        const int type = clickedItem->data(0, SignalTreeWidget::ITEM_TYPE_ROLE).toInt();
        if (type == SignalTreeWidget::ITEM_TYPE_GROUP) {
            hasGroupContext = true;
            targetIndices = signalTreeController_->CollectSignalIndices(clickedItem);
        } else if (type == SignalTreeWidget::ITEM_TYPE_SIGNAL) {
            targetIndices = signalTreeController_->CollectSelectedSignalIndices();
            if (targetIndices.isEmpty()) {
                targetIndices = signalTreeController_->CollectSignalIndices(clickedItem);
            }
        }
    } else {
        targetIndices = signalTreeController_->CollectSelectedSignalIndices();
    }
    ShowSignalActionsMenu(targetIndices, hasGroupContext,
                          signalTree_->viewport()->mapToGlobal(pos));
}

void MainWindow::UpdateSignalSearchResults(const QString& query) {
    if (!signalSearchResults_) return;
    signalSearchUpdating_ = true;
    QSignalBlocker blocker(signalSearchResults_);
    signalSearchResults_->clear();
    signalSearchResults_->setVisible(formatDocument_.HasFormat() && !query.trimmed().isEmpty());
    auto* caption = findChild<QLabel*>("signalSearchCaption");
    if (!formatDocument_.HasFormat() || query.trimmed().isEmpty()) {
        if (caption) caption->setText(tr("搜索信号"));
        signalSearchUpdating_ = false;
        return;
    }
    const QStringList terms = query.trimmed().toLower().split(
        QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    const QVector<int> checked = signalTreeController_
        ? signalTreeController_->CollectCheckedSignalIndices() : QVector<int>{};
    const auto& format = formatDocument_.Format();
    QVector<int> exact, partial;
    for (int i = 0; i < static_cast<int>(format.signalFormats.size()); ++i) {
        const auto& signal = format.signalFormats[static_cast<size_t>(i)];
        const QString searchable = QStringLiteral("%1 %2 %3 %4 %5")
            .arg(signal.name, signal.DisplayName(), signal.description, signal.groupPath, signal.unit)
            .toLower();
        bool matches = true;
        for (const auto& term : terms) {
            if (!searchable.contains(term)) { matches = false; break; }
        }
        if (!matches) continue;
        const bool wholeField = terms.contains(signal.DisplayName(), Qt::CaseInsensitive)
            || signal.DisplayName().compare(query.trimmed(), Qt::CaseInsensitive) == 0;
        (wholeField ? exact : partial).append(i);
    }
    exact.append(partial);
    for (int i : exact) {
        const auto& signal = format.signalFormats[static_cast<size_t>(i)];
        const QString detail = signal.unit.isEmpty() ? signal.description
            : tr("%1  [%2]").arg(signal.description, signal.unit);
        auto* item = new QTreeWidgetItem(signalSearchResults_,
                                         {signal.DisplayName(), signal.groupPath, detail});
        const QString tooltip = signal.DisplayName() + '\n' + signal.groupPath + '\n' + detail;
        for (int column = 0; column < 3; ++column) item->setToolTip(column, tooltip);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable | Qt::ItemIsSelectable
                       | Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled);
        item->setData(0, SignalTreeWidget::ITEM_TYPE_ROLE, SignalTreeWidget::ITEM_TYPE_SIGNAL);
        item->setData(0, SignalTreeWidget::SIGNAL_INDEX_ROLE, i);
        item->setCheckState(0, checked.contains(i) ? Qt::Checked : Qt::Unchecked);
    }
    if (caption) caption->setText(signalSearchResults_->topLevelItemCount() > 0
        ? tr("搜索结果：%1 个信号").arg(signalSearchResults_->topLevelItemCount())
        : tr("没有匹配信号，请尝试名称、分组或单位"));
    signalSearchUpdating_ = false;
}

void MainWindow::SyncSignalSearchChecks() {
    if (!signalSearchResults_ || !signalTreeController_) return;
    signalSearchUpdating_ = true;
    QSignalBlocker blocker(signalSearchResults_);
    const QVector<int> checked = signalTreeController_->CollectCheckedSignalIndices();
    for (int i = 0; i < signalSearchResults_->topLevelItemCount(); ++i) {
        auto* item = signalSearchResults_->topLevelItem(i);
        const int index = item->data(0, SignalTreeWidget::SIGNAL_INDEX_ROLE).toInt();
        item->setCheckState(0, checked.contains(index) ? Qt::Checked : Qt::Unchecked);
    }
    signalSearchUpdating_ = false;
}

void MainWindow::HandleSearchResultItemChanged(QTreeWidgetItem* item, int column) {
    if (signalSearchUpdating_ || !item || column != 0 || !signalTreeController_) return;
    const int index = item->data(0, SignalTreeWidget::SIGNAL_INDEX_ROLE).toInt();
    if (index < 0) return;
    signalTreeController_->SetSignalsChecked({index}, item->checkState(0) == Qt::Checked);
    SyncSignalSearchChecks();
    UpdateCharts();
}

void MainWindow::ShowSearchResultsMenu(const QPoint& pos) {
    if (!signalSearchResults_ || !formatDocument_.HasFormat()) return;
    auto* clicked = signalSearchResults_->itemAt(pos);
    QVector<int> indices;
    for (auto* item : signalSearchResults_->selectedItems()) {
        const int index = item->data(0, SignalTreeWidget::SIGNAL_INDEX_ROLE).toInt();
        if (index >= 0 && !indices.contains(index)) indices.append(index);
    }
    if (clicked) {
        const int index = clicked->data(0, SignalTreeWidget::SIGNAL_INDEX_ROLE).toInt();
        if (index >= 0 && !indices.contains(index)) indices.append(index);
    }
    ShowSignalActionsMenu(indices, false, signalSearchResults_->viewport()->mapToGlobal(pos));
}

void MainWindow::ShowSignalActionsMenu(const QVector<int>& targetIndices,
                                       bool hasGroupContext,
                                       const QPoint& globalPos) {
    if (!signalTreeController_ || !formatDocument_.HasFormat()) return;
    QMenu menu(this);

    menu.addAction(tr("全部折叠信号组"), signalTree_, &QTreeWidget::collapseAll);
    menu.addAction(tr("全部展开信号组"), signalTree_, &QTreeWidget::expandAll);
    menu.addSeparator();

    QString unit;
    const bool canMerge = DisplayGroupManager::CanMerge(targetIndices, formatDocument_.Format(), unit);
    bool hasActions = false;
    if (canMerge) {
        const QString title = hasGroupContext ? tr("合并显示（本组）") : tr("合并显示");
        menu.addAction(title, this, [this, targetIndices]() { HandleMergeRequested(targetIndices); });
        hasActions = true;
    }

    const bool canUnmerge = displayGroupManager_.HasMergedSignals(targetIndices);
    if (canUnmerge) {
        const QString title = hasGroupContext ? tr("取消合并（本组）") : tr("取消合并");
        menu.addAction(title, this, [this, targetIndices]() {
            displayGroupManager_.UnmergeSignals(targetIndices);
            UpdateCharts();
        });
        hasActions = true;
    }

    if (!targetIndices.isEmpty()) {
        if (hasActions) menu.addSeparator();
        if (hasGroupContext) {
            menu.addAction(tr("本组全部显示"), this, [this, targetIndices]() {
                if (!signalTreeController_) return;
                signalTreeController_->SetSignalsChecked(targetIndices, true);
                SyncSignalSearchChecks();
                UpdateCharts();
            });
            menu.addAction(tr("本组全部隐藏"), this, [this, targetIndices]() {
                if (!signalTreeController_) return;
                signalTreeController_->SetSignalsChecked(targetIndices, false);
                displayGroupManager_.RemoveSignals(targetIndices);
                SyncSignalSearchChecks();
                UpdateCharts();
            });
        } else {
            menu.addAction(tr("显示所选信号"), this, [this, targetIndices]() {
                if (!signalTreeController_) return;
                signalTreeController_->SetSignalsChecked(targetIndices, true);
                SyncSignalSearchChecks();
                UpdateCharts();
            });
            menu.addAction(tr("隐藏所选信号"), this, [this, targetIndices]() {
                if (!signalTreeController_) return;
                signalTreeController_->SetSignalsChecked(targetIndices, false);
                displayGroupManager_.RemoveSignals(targetIndices);
                SyncSignalSearchChecks();
                UpdateCharts();
            });
        }
        hasActions = true;
    }

    if (targetIndices.size() == 1) {
        if (hasActions) menu.addSeparator();
        const int signalIndex = targetIndices.first();
        if (mixedMode_ && !liveMode_) {
            menu.addAction(tr("当前读取窗口统计..."), this, [this, signalIndex]() {
                if (mixedLoader_->Busy()) {
                    QMessageBox::information(this, tr("窗口统计"), tr("正在读取新范围，请等待完成后查看"));
                    return;
                }
                const auto& values = mixedDataSession_.LastRead().statistics;
                if (signalIndex >= values.size() || values[signalIndex].count == 0) {
                    QMessageBox::information(this, tr("窗口统计"), tr("请先在时序页勾选此信号并选择时间范围"));
                    return;
                }
                const auto& stats = values[signalIndex];
                QMessageBox::information(this, tr("窗口统计"),
                    tr("原始有效样本：%1\n最小值：%2\n最大值：%3\n统计在显示抽稀前计算，不含显示比例/平移。")
                    .arg(stats.count).arg(stats.min, 0, 'g', 17).arg(stats.max, 0, 'g', 17));
            });
        }
        menu.addAction(tr("信号属性…"), this, [this, signalIndex]() {
            ShowSignalTransformDialog(signalIndex);
        });
        if (!seriesProcessing_.Transform(signalIndex).IsIdentity()) {
            menu.addAction(tr("复原信号显示"), this, [this, signalIndex]() {
                seriesProcessing_.ResetTransform(signalIndex);
                UpdateCharts();
            });
        }
        hasActions = true;
    }
    if (!targetIndices.isEmpty()) {
        if (hasActions) menu.addSeparator();
        menu.addAction(tr("信号运算…"), this, [this, targetIndices]() {
            ShowDifferenceDialog(targetIndices);
        });
        hasActions = true;
    }

    if (hasActions) menu.addSeparator();
    menu.addAction(tr("清空所有画布"), this, &MainWindow::ClearDisplayedSignals)
        ->setObjectName("clearAllDisplays");

    menu.exec(globalPos);
}

void MainWindow::HandleSignalsDropped(const QVector<int>& indices) {
    if (!signalTreeController_) return;
    signalTreeController_->SetSignalsChecked(indices, true);
    displayGroupManager_.RemoveSignals(indices);
    SyncSignalSearchChecks();
    UpdateCharts();
}

void MainWindow::ClearDisplayedSignals() {
    if (!signalTreeController_) return;
    if (mixedLoader_) mixedLoader_->Reset();
    signalTreeController_->SetAllSignalsChecked(false);
    displayGroupManager_.Clear();
    seriesProcessing_.ClearDerivedSignals();
    if (trajectoryView_) trajectoryView_->ClearDisplayedPlots();
    SyncSignalSearchChecks();
    UpdateCharts();
    UpdateStatus(tr("已清空所有画布，已加载的数据仍保留，可重新选择信号"));
}

void MainWindow::HandleMergeRequested(const QVector<int>& indices) {
    if (!formatDocument_.HasFormat()) return;
    if (signalTreeController_) {
        signalTreeController_->SetSignalsChecked(indices, true);
        SyncSignalSearchChecks();
    }
    QString error;
    if (!displayGroupManager_.MergeSignals(indices, formatDocument_.Format(), error)) {
        if (!error.isEmpty()) QMessageBox::information(this, tr("合并失败"), error);
        return;
    }
    UpdateCharts();
}

void MainWindow::HandleReorderRequested(int fromIndex, int toIndex) {
    Q_UNUSED(fromIndex)
    Q_UNUSED(toIndex)
}

void MainWindow::HandleHideSignalsRequested(const QVector<int>& indices) {
    if (!signalTreeController_) return;
    QVector<int> rawSignals;
    bool removedDerived = false;
    for (int index : indices) {
        if (index < 0) {
            seriesProcessing_.RemoveDerivedSignal(index);
            removedDerived = true;
        } else {
            rawSignals.append(index);
        }
    }
    if (removedDerived && (!mixedMode_ || liveMode_)) {
        seriesProcessing_.RebuildDerived(liveMode_ ? liveSession_.SeriesData() : OfflineSeries());
    }
    signalTreeController_->SetSignalsChecked(rawSignals, false);
    displayGroupManager_.RemoveSignals(rawSignals);
    SyncSignalSearchChecks();
    UpdateCharts();
}

void MainWindow::HandleSplitRequested(const QVector<int>& indices) {
    displayGroupManager_.UnmergeSignals(indices);
    UpdateCharts();
}

void MainWindow::ShowSignalTransformDialog(int signalIndex) {
    if (!formatDocument_.HasFormat() || signalIndex < 0
        || signalIndex >= static_cast<int>(formatDocument_.Format().signalFormats.size())) return;
    const auto& signal = formatDocument_.Format().signalFormats[static_cast<size_t>(signalIndex)];
    SignalTransformDialog dialog(signal.QualifiedDisplayName(),
                                 seriesProcessing_.Transform(signalIndex), this);
    if (dialog.exec() != QDialog::Accepted) return;
    seriesProcessing_.SetTransform(signalIndex, dialog.Transform());
    UpdateCharts();
}

void MainWindow::ShowDifferenceDialog(const QVector<int>& suggestedSignals) {
    if (!formatDocument_.HasFormat() || formatDocument_.Format().signalFormats.empty()) {
        QMessageBox::information(this, tr("信号运算"), tr("请先加载格式或数据。"));
        return;
    }
    const int initialLeft = suggestedSignals.value(0, 0);
    const int initialRight = suggestedSignals.value(1,
        formatDocument_.Format().signalFormats.size() > 1 ? 1 : 0);
    DifferenceDialog dialog(formatDocument_.Format(), initialLeft, initialRight, this, seriesProcessing_.DerivedDefinitions());
    if (dialog.exec() != QDialog::Accepted) return;
    QString error;
    if (!CreateDerived(dialog.LeftSignal(), dialog.RightSignal(), dialog.Operation(), error,
                       dialog.Interpolate(), dialog.HoldPrevious(), dialog.LeftTransform(),
                       dialog.RightTransform(), dialog.SparseTimeline())) {
        QMessageBox::information(this, tr("无法创建关系图"), error);
    } else {
#ifdef PAT_ENABLE_QT_CHARTS
        dataViewTabs_->setCurrentWidget(chartArea_);
#endif
    }
}

bool MainWindow::CreateDerived(int leftSignal, int rightSignal,
                               pat::SeriesOperation operation, QString& errorMessage, bool interpolate, bool holdPrevious,
                               pat::DisplayTransform leftTransform, pat::DisplayTransform rightTransform,
                               bool sparseTimeline) {
    if (!seriesProcessing_.AddDerived(leftSignal, rightSignal, operation, errorMessage, interpolate,
                                      holdPrevious, leftTransform, rightTransform, sparseTimeline)) return false;
    if (!mixedMode_) {
        seriesProcessing_.RebuildDerived(liveMode_ ? liveSession_.SeriesData() : dataSession_.Series());
    }
    UpdateCharts();
    return true;
}

bool MainWindow::CreateDifference(int leftSignal, int rightSignal, QString& errorMessage) {
    return CreateDerived(leftSignal, rightSignal, pat::SeriesOperation::Difference, errorMessage);
}

bool MainWindow::CreateSum(int leftSignal, int rightSignal, QString& errorMessage) {
    return CreateDerived(leftSignal, rightSignal, pat::SeriesOperation::Sum, errorMessage);
}

#ifdef PAT_ENABLE_SERIAL
void MainWindow::SetupSerialDock() {
    auto* dock = new QDockWidget(tr("串口采集"), this);
    dock->setObjectName(QStringLiteral("serialCaptureDock"));
    auto* panel = new QWidget(dock);
    panel->setObjectName(QStringLiteral("serialPanel"));
    auto* form = new QFormLayout(panel);

    portCombo_ = new QComboBox(panel);
    auto* refreshButton = new QPushButton(tr("刷新"), panel);
    auto* portRow = new QWidget(panel);
    auto* portLayout = new QHBoxLayout(portRow);
    portLayout->setContentsMargins(0, 0, 0, 0);
    portLayout->addWidget(portCombo_, 1);
    portLayout->addWidget(refreshButton);
    form->addRow(tr("串口"), portRow);
    connect(refreshButton, &QPushButton::clicked, this, &MainWindow::RefreshSerialPorts);

    baudSpin_ = new QSpinBox(panel);
    baudSpin_->setRange(300, 4000000);
    baudSpin_->setValue(230400);
    form->addRow(tr("波特率"), baudSpin_);

    dataBitsCombo_ = new QComboBox(panel);
    for (int bits : {5, 6, 7, 8}) dataBitsCombo_->addItem(QString::number(bits), bits);
    dataBitsCombo_->setCurrentIndex(3);
    form->addRow(tr("数据位"), dataBitsCombo_);

    parityCombo_ = new QComboBox(panel);
    parityCombo_->addItem(tr("无"), static_cast<int>(QSerialPort::NoParity));
    parityCombo_->addItem(tr("偶校验"), static_cast<int>(QSerialPort::EvenParity));
    parityCombo_->addItem(tr("奇校验"), static_cast<int>(QSerialPort::OddParity));
    form->addRow(tr("校验"), parityCombo_);

    stopBitsCombo_ = new QComboBox(panel);
    stopBitsCombo_->addItem(tr("1 位"), static_cast<int>(QSerialPort::OneStop));
    stopBitsCombo_->addItem(tr("1.5 位"), static_cast<int>(QSerialPort::OneAndHalfStop));
    stopBitsCombo_->addItem(tr("2 位"), static_cast<int>(QSerialPort::TwoStop));
    form->addRow(tr("停止位"), stopBitsCombo_);

    flowControlCombo_ = new QComboBox(panel);
    flowControlCombo_->addItem(tr("无"), static_cast<int>(QSerialPort::NoFlowControl));
    flowControlCombo_->addItem(tr("硬件"), static_cast<int>(QSerialPort::HardwareControl));
    flowControlCombo_->addItem(tr("软件"), static_cast<int>(QSerialPort::SoftwareControl));
    form->addRow(tr("流控"), flowControlCombo_);

    timeoutSpin_ = new QSpinBox(panel);
    timeoutSpin_->setRange(0, 60000);
    timeoutSpin_->setValue(5000);
    timeoutSpin_->setSuffix(tr(" ms"));
    timeoutSpin_->setToolTip(tr("无数据告警时间；0 表示关闭告警"));
    form->addRow(tr("无数据告警"), timeoutSpin_);

    logDirectoryEdit_ = new QLineEdit(QDir::homePath() + QStringLiteral("/PAT Logs"), panel);
    auto* browseButton = new QPushButton(tr("选择"), panel);
    auto* logRow = new QWidget(panel);
    auto* logLayout = new QHBoxLayout(logRow);
    logLayout->setContentsMargins(0, 0, 0, 0);
    logLayout->addWidget(logDirectoryEdit_, 1);
    logLayout->addWidget(browseButton);
    form->addRow(tr("日志目录"), logRow);
    connect(browseButton, &QPushButton::clicked, this, [this]() {
        const QString path = QFileDialog::getExistingDirectory(this, tr("选择日志目录"),
                                                                logDirectoryEdit_->text());
        if (!path.isEmpty()) logDirectoryEdit_->setText(path);
    });

    startCaptureButton_ = new QPushButton(tr("开始采集"), panel);
    stopCaptureButton_ = new QPushButton(tr("停止采集"), panel);
    pauseDisplayButton_ = new QPushButton(tr("暂停显示"), panel);
    followLatestCheck_ = new QCheckBox(tr("跟随最新采样"), panel);
    followLatestCheck_->setChecked(true);
    stopCaptureButton_->setEnabled(false);
    pauseDisplayButton_->setEnabled(false);
    auto* buttons = new QWidget(panel);
    auto* buttonLayout = new QHBoxLayout(buttons);
    buttonLayout->setContentsMargins(0, 0, 0, 0);
    buttonLayout->addWidget(startCaptureButton_);
    buttonLayout->addWidget(stopCaptureButton_);
    buttonLayout->addWidget(pauseDisplayButton_);
    form->addRow(buttons);
    form->addRow(tr("曲线"), followLatestCheck_);
    liveFrameTable_ = new QTableWidget(panel);
    liveFrameTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    liveFrameTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    liveFrameTable_->setMinimumHeight(170);
    form->addRow(tr("最近帧"), liveFrameTable_);
    connect(startCaptureButton_, &QPushButton::clicked, this, &MainWindow::StartSerialCapture);
    connect(stopCaptureButton_, &QPushButton::clicked, this, &MainWindow::StopSerialCapture);
    connect(pauseDisplayButton_, &QPushButton::clicked, this, [this]() {
        displayPaused_ = !displayPaused_;
        if (trajectoryView_) trajectoryView_->SetPaused(displayPaused_);
        pauseDisplayButton_->setText(displayPaused_ ? tr("恢复显示") : tr("暂停显示"));
        if (!displayPaused_ && liveSession_.HasData() && chartArea_
            && dataViewTabs_ && dataViewTabs_->currentIndex() == 0) {
            liveSession_.UpdateStatistics();
            chartArea_->SetStatistics(liveSession_.Statistics());
            if (!liveChartsInitialized_) {
                UpdateCharts();
                liveChartsInitialized_ = true;
            }
            chartArea_->RefreshLiveData(followLatestCheck_->isChecked());
        }
    });
    connect(followLatestCheck_, &QCheckBox::toggled, this, [this](bool enabled) {
        if (enabled && !displayPaused_ && liveMode_ && liveSession_.HasData() && chartArea_
            && dataViewTabs_ && dataViewTabs_->currentIndex() == 0) {
            chartArea_->RefreshLiveData(true);
        }
    });

    dock->setWidget(panel);
    addDockWidget(Qt::RightDockWidgetArea, dock);
    if (viewMenu_) {
        viewMenu_->addSeparator();
        viewMenu_->addAction(dock->toggleViewAction());
    }
    dock->hide();
    RefreshSerialPorts();
}

void MainWindow::RefreshSerialPorts() {
    if (!portCombo_) return;
    const QString selected = portCombo_->currentData().toString();
    portCombo_->clear();
    for (const auto& info : QSerialPortInfo::availablePorts()) {
        QString label = info.portName();
        if (!info.description().isEmpty()) label += QStringLiteral(" — %1").arg(info.description());
        portCombo_->addItem(label, info.portName());
    }
    const int index = portCombo_->findData(selected);
    if (index >= 0) portCombo_->setCurrentIndex(index);
}

void MainWindow::StartSerialCapture() {
    if (serialThread_) return;
    if (!formatDocument_.HasFormat() || !formatDocument_.Format().HasFraming()) {
        QMessageBox::information(this, tr("提示"), tr("请先加载带 framing 的协议模板"));
        return;
    }
    if (!portCombo_ || portCombo_->currentIndex() < 0) {
        QMessageBox::information(this, tr("提示"), tr("请连接串口设备并刷新端口列表"));
        return;
    }
    pat::SerialCaptureConfig config;
    config.portName = portCombo_->currentData().toString();
    config.baudRate = baudSpin_->value();
    config.dataBits = static_cast<QSerialPort::DataBits>(dataBitsCombo_->currentData().toInt());
    config.parity = static_cast<QSerialPort::Parity>(parityCombo_->currentData().toInt());
    config.stopBits = static_cast<QSerialPort::StopBits>(stopBitsCombo_->currentData().toInt());
    config.flowControl = static_cast<QSerialPort::FlowControl>(flowControlCombo_->currentData().toInt());
    config.inactivityTimeoutMs = timeoutSpin_->value();
    config.logDirectory = logDirectoryEdit_->text().trimmed();

    liveSession_.Reset(formatDocument_.Format());
    seriesProcessing_.ClearDerivedSamples();
    liveMode_ = true;
    displayPaused_ = false;
    if (trajectoryView_) {
        trajectoryView_->ResetSession();
        trajectoryView_->SetPaused(false);
    }
    liveChartsInitialized_ = false;
    pauseDisplayButton_->setText(tr("暂停显示"));
    followLatestCheck_->setChecked(true);
    if (liveFrameTable_) {
        QStringList headers = {tr("序号")};
        for (const auto& signal : formatDocument_.Format().signalFormats) {
            headers.append(signal.QualifiedDisplayName());
        }
        liveFrameTable_->setColumnCount(headers.size());
        liveFrameTable_->setHorizontalHeaderLabels(headers);
        liveFrameTable_->setRowCount(0);
    }
    if (signalTreeController_->CollectCheckedSignalIndices().isEmpty()) {
        QVector<int> defaults;
        const int count = std::min(4, static_cast<int>(formatDocument_.Format().signalFormats.size()));
        for (int i = 0; i < count; ++i) defaults.append(i);
        signalTreeController_->SetSignalsChecked(defaults, true);
    }
    SyncSignalSearchChecks();
    if (chartArea_) {
        chartArea_->ResetSessionView();
        chartArea_->SetSeries(&liveSession_.SeriesData());
        chartArea_->SetAxisTitle(tr("采样序号"));
    }
    UpdateCharts();
    liveChartsInitialized_ = true;

    qRegisterMetaType<QVector<pat::LiveSample>>();
    serialThread_ = new QThread(this);
    serialWorker_ = new pat::SerialCaptureWorker(formatDocument_.Format(), config);
    serialWorker_->moveToThread(serialThread_);
    connect(serialThread_, &QThread::started, serialWorker_, &pat::SerialCaptureWorker::Start);
    connect(serialWorker_, &pat::SerialCaptureWorker::Started, this,
            [this](const QString& raw, const QString& csv) {
                UpdateStatus(tr("串口已打开，等待有效帧；原始日志：%1；解析日志：%2").arg(raw, csv));
            });
    connect(serialWorker_, &pat::SerialCaptureWorker::SamplesReady,
            this, &MainWindow::HandleSerialSamples);
    connect(serialWorker_, &pat::SerialCaptureWorker::Progress, this,
            [this](quint64 bytes, quint64 frames, quint64 skipped) {
                if (captureStatsLabel_) {
                    captureStatsLabel_->setText(tr("已收到 %1 字节；已解析 %2 帧；跳过 %3 字节")
                                                     .arg(bytes).arg(frames).arg(skipped));
                }
            });
    connect(serialWorker_, &pat::SerialCaptureWorker::Status,
            this, [this](const QString& message) { UpdateStatus(message); });
    connect(serialWorker_, &pat::SerialCaptureWorker::Error,
            this, [this](const QString& message) { UpdateStatus(message); });
    connect(serialWorker_, &pat::SerialCaptureWorker::Stopped,
            this, &MainWindow::HandleSerialStopped);
    connect(serialWorker_, &pat::SerialCaptureWorker::Stopped,
            serialThread_, &QThread::quit);
    connect(serialThread_, &QThread::finished, serialWorker_, &QObject::deleteLater);
    QThread* thread = serialThread_;
    connect(thread, &QThread::finished, this, [this, thread]() {
        if (serialThread_ == thread) {
            serialThread_ = nullptr;
            serialWorker_ = nullptr;
            startCaptureButton_->setEnabled(true);
        }
        thread->deleteLater();
    });
    captureRunning_ = true;
    if (captureStatsLabel_) captureStatsLabel_->setText(tr("已收到 0 字节；已解析 0 帧；跳过 0 字节"));
    startCaptureButton_->setEnabled(false);
    stopCaptureButton_->setEnabled(true);
    pauseDisplayButton_->setEnabled(true);
    serialThread_->start();
}

void MainWindow::StopSerialCapture() {
    if (!serialWorker_) return;
    stopCaptureButton_->setEnabled(false);
    QMetaObject::invokeMethod(serialWorker_, "Stop", Qt::QueuedConnection);
}

void MainWindow::HandleSerialSamples(const QVector<pat::LiveSample>& samples, quint64 skippedBytes) {
    if (!liveMode_ || samples.isEmpty()) return;
    for (const auto& sample : samples) {
        liveSession_.Append(sample.index, sample.values);
        seriesProcessing_.AppendLive(sample.index, sample.values);
        if (liveFrameTable_) {
            if (liveFrameTable_->rowCount() >= 100) liveFrameTable_->removeRow(0);
            const int row = liveFrameTable_->rowCount();
            liveFrameTable_->insertRow(row);
            liveFrameTable_->setItem(row, 0,
                                     new QTableWidgetItem(QString::number(sample.index)));
            for (qsizetype i = 0; i < sample.values.size(); ++i) {
                liveFrameTable_->setItem(row, static_cast<int>(i + 1),
                                         new QTableWidgetItem(QString::number(sample.values[i], 'g', 12)));
            }
        }
    }
    if (liveFrameTable_) liveFrameTable_->scrollToBottom();
    UpdateStatus(tr("已解析 %1 帧；跳过 %2 字节")
                     .arg(samples.last().index + 1).arg(skippedBytes));
    if (trajectoryView_) trajectoryView_->RequestRefresh();
    if (displayPaused_ || (dataViewTabs_ && dataViewTabs_->currentIndex() != 0)) return;
    liveSession_.UpdateStatistics();
    if (chartArea_) {
        chartArea_->SetStatistics(liveSession_.Statistics());
        if (!liveChartsInitialized_) {
            UpdateCharts();
            liveChartsInitialized_ = true;
        } else {
            chartArea_->RefreshLiveData(followLatestCheck_->isChecked());
        }
    }
}

void MainWindow::HandleSerialStopped() {
    captureRunning_ = false;
    stopCaptureButton_->setEnabled(false);
    pauseDisplayButton_->setEnabled(false);
}
#endif
