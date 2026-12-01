#include "core/CaptureSession.h"
#include "core/FormatDefinition.h"
#include "core/FrameExporter.h"
#include "core/InputReader.h"
#include "core/MixedDataSession.h"
#include "core/LogCrc32.h"
#include "core/LiveDataSession.h"
#include "core/RecordDecoder.h"
#include "core/RecordParser.h"
#include "core/SerialFrameAssembler.h"
#include "core/SeriesProcessing.h"
#include "core/PlotCsvExporter.h"
#include "core/TrajectoryData.h"
#include "core/UnifiedLogWriter.h"
#include "core/VmcLogReader.h"

#include <QFile>
#include <QFileInfo>
#include <QBuffer>
#include <QCryptographicHash>
#include <QTemporaryDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QtEndian>
#include <QtTest>

#include <cmath>

namespace {

constexpr auto kFramedFormat = R"({
  "schema_version": 2,
  "template_id": "sensor",
  "record_size": 4,
  "endianness": "little",
  "framing": {"kind": "fixed_header", "header_hex": "AA55", "frame_length": 4},
  "signals": [{"name": "temperature", "byte_offset": 2, "value_type": "int16",
               "scale": 0.1, "bias": -40, "unit": "C"}]
})";

template <typename T>
void AppendBig(QByteArray& bytes, T value) {
    const qsizetype offset = bytes.size();
    bytes.resize(offset + qsizetype(sizeof(T)));
    qToBigEndian<T>(value, reinterpret_cast<uchar*>(bytes.data() + offset));
}

template <typename T>
void AppendLittle(QByteArray& bytes, T value) {
    const qsizetype offset = bytes.size();
    bytes.resize(offset + qsizetype(sizeof(T)));
    qToLittleEndian<T>(value, reinterpret_cast<uchar*>(bytes.data() + offset));
}

QByteArray SyntheticVmcLog(int recordCount, bool includeMetadata = true) {
    QByteArray bytes(84, '\0');
    const QByteArray format("temp@i16,count@u8,energy@u64");
    bytes.append(char(0xA5));
    bytes.append(char(0x37));
    AppendLittle<quint16>(bytes, 0x0123);
    QByteArray topic(16, '\0');
    topic.replace(0, 6, QByteArrayLiteral("sensor"));
    bytes.append(topic);
    AppendBig<quint16>(bytes, quint16(format.size()));
    bytes.append(format);
    for (int i = 0; i < recordCount; ++i) {
        bytes.append(char(0x5A));
        bytes.append(char(0x80 | (i & 0x0f)));
        AppendLittle<quint16>(bytes, 0x0123);
        AppendBig<quint64>(bytes, quint64(1000 + i * 10));
        bytes.append(char(11));
        AppendBig<quint16>(bytes, quint16(qint16(i % 200 - 100)));
        bytes.append(char(i & 0xff));
        AppendBig<quint64>(bytes, quint64(9000000000ULL + quint64(i)));
    }
    if (includeMetadata) {
        bytes.append(char(0x5A));
        bytes.append(char(0x44));
        AppendLittle<quint16>(bytes, 0x0100);
        AppendBig<quint64>(bytes, 999999);
        bytes.append(char(3));
        bytes.append("abc", 3);
    }
    bytes.append(QByteArray(17, char(0xFF)));
    return bytes;
}

}  // namespace

class CoreTests : public QObject {
    Q_OBJECT

private slots:
    void legacyAndEndian();
    void framedAcrossChunks();
    void replayUsesSameDecoder();
    void invalidFraming();
    void invalidBitSelection();
    void cp01B3NavigationChecksum();
    void hexTextAndExport();
    void longContinuousHexText();
    void liveBufferBounded();
    void captureLogsAreIndependentOfDisplay();
    void oneHourSimulatedStream();
    void legacyFileRegression();
    void jsonGuideExampleDecodes();
    void trajectoryPairsByRecordOrSampleIndex();
    void displayTransformAndDifferenceSeries();
    void vmcReaderAndUnifiedRoundTrip();
    void aoaMixedRoutesAndTimeScale();
    void mixedReaderHonorsCacheBudget();
    void mixedWindowQueriesAndAlignment();
    void widePlotCsvRetainsOriginalSamples();
    void indexedFixedRecordsAndCrossStreamPairing();
    void vmcProvidedSampleRegression();
    void vmcHaSampleRegression();
    void vmcPartialTailRecovery();
    void vmcLengthFaultRecovery();
    void vmcSyncFaultRecovery();
    void vmcKangdingSampleRegression_data();
    void vmcKangdingSampleRegression();
    void vmcTwentyFoldStress();
};

void CoreTests::vmcSyncFaultRecovery() {
    QTemporaryDir dir;
    const QString path = dir.filePath("sync.bin");
    const QByteArray clean = SyntheticVmcLog(7, false);
    const int start = clean.size() - 17 - 7 * 24;
    for (int scenario = 0; scenario < 5; ++scenario) {
        QByteArray broken = clean;
        quint64 count = 6, skipped = 24;
        if (scenario == 0) broken[start + 24] = char(0x33); // Damaged sync byte.
        if (scenario == 1) { // Extra bytes, including a false 5A candidate.
            broken.insert(start + 24, QByteArray::fromHex("335a000000")); count = 7; skipped = 5;
        }
        if (scenario == 2) { // Lost bytes shift the next expected boundary.
            broken.remove(start + 24, 3); skipped = 21;
        }
        if (scenario == 3) { // Too-short garbage tail must not hide preceding valid data.
            broken = clean.left(start + 24) + QByteArray::fromHex("335a00");
            count = 1; skipped = 3;
        }
        if (scenario == 4) { // Recovery crosses a scan-block boundary.
            broken.insert(start + 24, QByteArray(65537, char(0x33)));
            count = 7; skipped = 65537;
        }
        QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(broken), qint64(broken.size())); file.close();
        pat::VmcLogReader reader;
        pat::VmcLogInspection inspection;
        QString error;
        QVERIFY2(reader.Inspect(path, inspection, error), qPrintable(error));
        QCOMPARE(inspection.summary.routedRecordCount, count);
        QCOMPARE(inspection.summary.skippedRegions, quint64(1));
        QCOMPARE(inspection.summary.skippedBytes, skipped);
        const auto& fault = inspection.summary.faults.first();
        QCOMPARE(fault.offset, qint64(start + 24));
        QCOMPARE(fault.kind, QStringLiteral("invalid_sync"));
        QCOMPARE(fault.resumed, scenario != 3);
        pat::UnifiedLogWriter writer;
        pat::UnifiedLogWriteResult result;
        QVERIFY2(writer.ConvertVmcFiles({path}, dir.filePath("out.patbin"), dir.filePath("out.json"), {}, result, error), qPrintable(error));
        QCOMPARE(result.routedRecordCount, count);
        QVERIFY(result.faultReport.first().contains("同步字非法"));
        QFile report(result.jsonPath); QVERIFY(report.open(QIODevice::ReadOnly));
        const auto detail = QJsonDocument::fromJson(report.readAll()).object()["source_segments"].toArray().first()
            .toObject()["parse_fault_report"].toObject()["details"].toArray().first().toObject();
        QCOMPARE(detail["kind"].toString(), QStringLiteral("invalid_sync"));
        QVERIFY(detail["message_id"].isNull());
        QCOMPARE(detail["observed_sync"].toInt(), fault.observedSync);
        QVERIFY(file.open(QIODevice::ReadOnly)); QCOMPARE(file.readAll(), broken); file.close();
        int checks = 0;
        QVERIFY(!reader.Inspect(path, inspection, error, [&] { return ++checks > 2; }));
        QVERIFY(error.contains("取消"));
    }
}

void CoreTests::vmcLengthFaultRecovery() {
    QTemporaryDir dir;
    const QString path = dir.filePath("length.bin");
    const QByteArray clean = SyntheticVmcLog(7, false);
    const int start = clean.size() - 17 - 7 * 24;
    for (int length : {3, 30, 240}) {
        QByteArray broken = clean;
        broken[start + 24 + 12] = char(length);
        QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(broken), qint64(broken.size())); file.close();
        pat::VmcLogReader reader;
        pat::VmcLogInspection inspection;
        QString error;
        QVERIFY2(reader.Inspect(path, inspection, error), qPrintable(error));
        QCOMPARE(inspection.summary.routedRecordCount, quint64(6));
        QCOMPARE(inspection.summary.skippedRegions, quint64(1));
        QCOMPARE(inspection.summary.skippedBytes, quint64(24));
        QCOMPARE(inspection.summary.faults.first().offset, qint64(start+24));
        QVERIFY(inspection.summary.faults.first().resumed);
        pat::UnifiedLogWriter writer;
        pat::UnifiedLogWriteResult result;
        QVERIFY2(writer.ConvertVmcFiles({path}, dir.filePath("out.patbin"), dir.filePath("out.json"), {}, result, error), qPrintable(error));
        QCOMPARE(result.routedRecordCount, quint64(6));
        QVERIFY(!result.faultReport.isEmpty());
        QFile report(result.jsonPath); QVERIFY(report.open(QIODevice::ReadOnly));
        const auto faultReport = QJsonDocument::fromJson(report.readAll()).object()["source_segments"].toArray().first()
            .toObject()["parse_fault_report"].toObject();
        QCOMPARE(faultReport["skipped_regions"].toInteger(), qint64(1));
        QCOMPARE(faultReport["details"].toArray().first().toObject()["declared_length"].toInt(), length);
        QVERIFY(file.open(QIODevice::ReadOnly)); QCOMPARE(file.readAll(), broken);
    }
    QByteArray withMetadata = SyntheticVmcLog(2, true);
    withMetadata[start + 12] = char(3);
    QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(withMetadata); file.close();
    pat::VmcLogReader reader;
    pat::VmcLogInspection inspection;
    QString error;
    QVERIFY2(reader.Inspect(path, inspection, error), qPrintable(error));
    QCOMPARE(inspection.summary.routedRecordCount, quint64(1));
    QCOMPARE(inspection.summary.metadataRecordCount, quint64(1));
    int checks = 0;
    QVERIFY(!reader.Inspect(path, inspection, error, [&] { return ++checks > 1; }));
    QVERIFY(error.contains("取消"));
}

void CoreTests::vmcPartialTailRecovery() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QByteArray prefix = SyntheticVmcLog(5, false);
    prefix.chop(17);
    const QByteArray partial = QByteArray::fromHex("5a80123400000121f148ffffff");
    QByteArray tail = partial;
    tail[2] = char(0x23); tail[3] = char(0x01); // Known sensor message.
    tail.append(QByteArray(53, char(0xFF)));
    const auto writeSource = [&](const QByteArray& bytes) {
        QFile file(dir.filePath("source.bin"));
        if (!file.open(QIODevice::WriteOnly)) return false;
        return file.write(bytes) == bytes.size();
    };
    const QString path = dir.filePath("source.bin");
    QString error;
    pat::VmcLogReader reader;
    pat::VmcLogInspection inspected;
    QVERIFY(writeSource(prefix + tail));
    QVERIFY2(reader.Inspect(path, inspected, error), qPrintable(error));
    QCOMPARE(inspected.summary.recordCount, quint64(5));
    QCOMPARE(inspected.summary.discardedTailRecords, quint64(1));
    QCOMPARE(inspected.summary.discardedTailBytes, quint64(tail.size()));
    QCOMPARE(inspected.summary.discardedTailOffset, qint64(prefix.size()));
    QCOMPARE(inspected.summary.terminalMarkerBytes, quint64(0));
    QCOMPARE(inspected.summary.trailingFillBytes, quint64(0));

    pat::UnifiedLogWriter writer;
    pat::UnifiedLogWriteResult converted;
    const QString bin = dir.filePath("out.patbin"), json = dir.filePath("out.json");
    QVERIFY2(writer.ConvertVmcFiles({path, path}, bin, json, {}, converted, error), qPrintable(error));
    QCOMPARE(converted.sourceRecordCount, quint64(10));
    QCOMPARE(converted.discardedTailRecords, quint64(2));
    QCOMPARE(converted.discardedTailBytes, quint64(2 * tail.size()));
    QFile jsonFile(json);
    QVERIFY(jsonFile.open(QIODevice::ReadOnly));
    const auto root = QJsonDocument::fromJson(jsonFile.readAll()).object();
    const auto segments = root.value("source_segments").toArray();
    QCOMPARE(segments.size(), 2);
    for (const auto& value : segments) {
        const auto segment = value.toObject();
        QCOMPARE(segment.value("discarded_tail_records").toInteger(), qint64(1));
        QCOMPARE(segment.value("discarded_tail_bytes").toInteger(), qint64(tail.size()));
        QCOMPARE(segment.value("discarded_tail_offset").toInteger(), qint64(prefix.size()));
    }
    pat::FormatDefinition format;
    QVERIFY2(pat::LoadFormatFromJson(json, format, error), qPrintable(error));
    pat::MixedDataSession session;
    QVERIFY2(session.Open(bin, format, error), qPrintable(error));
    QCOMPARE(session.RecordCount(), quint64(10));
    QVERIFY2(session.LoadSignals({0}, error), qPrintable(error));
    QFile original(path);
    QVERIFY(original.open(QIODevice::ReadOnly));
    QCOMPARE(original.readAll(), prefix + tail);
    original.close();

    // A single non-FF byte, even beyond the first tail-read block, is corruption.
    QVERIFY(writeSource(prefix + tail + QByteArray(65536, char(0xFF)) + char(0)));
    QVERIFY(!reader.Inspect(path, inspected, error));
    QVERIFY(error.contains(QStringLiteral("非 FF")));
    QVERIFY(!writer.ConvertVmcFiles({path}, dir.filePath("bad.patbin"),
                                    dir.filePath("bad.json"), {}, converted, error));
    QVERIFY(!QFileInfo::exists(dir.filePath("bad.patbin")));
    // An unknown ID, a non-FF timestamp end, or an ordinary truncated record is not recoverable.
    QByteArray unknown = tail; unknown[2] = char(0xFE);
    QVERIFY(writeSource(prefix + unknown));
    QVERIFY(!reader.Inspect(path, inspected, error));
    QByteArray noTimestampTail = tail; noTimestampTail[11] = char(0x01);
    QVERIFY(writeSource(prefix + noTimestampTail));
    QVERIFY(reader.Inspect(path, inspected, error));
    QCOMPARE(inspected.summary.skippedRegions, quint64(1));
    QVERIFY(!inspected.summary.faults.first().resumed);
    QVERIFY(writeSource(prefix.left(prefix.size() - 1)));
    QVERIFY(!reader.Inspect(path, inspected, error));
    // Cancellation is also observed while validating a long FF suffix.
    QVERIFY(writeSource(prefix + tail + QByteArray(200000, char(0xFF))));
    int checks = 0;
    QVERIFY(!reader.Inspect(path, inspected, error, [&] { return ++checks > 13; }));
    QVERIFY(error.contains(QStringLiteral("取消")));
    pat::UnifiedLogWriteOptions options;
    options.isCancelled = [] { return true; };
    QVERIFY(!writer.ConvertVmcFiles({path}, dir.filePath("cancel.patbin"),
                                    dir.filePath("cancel.json"), options, converted, error));
    QVERIFY(!QFileInfo::exists(dir.filePath("cancel.patbin")));
}

void CoreTests::vmcKangdingSampleRegression_data() {
    QTest::addColumn<QString>("name");
    QTest::addColumn<quint64>("records");
    QTest::addColumn<qint64>("offset");
    QTest::newRow("driving") << QStringLiteral("康定1024开车数据.bin") << quint64(1311942) << qint64(0x2e59ff8);
    QTest::newRow("hovering") << QStringLiteral("康定1024悬停数据.bin") << quint64(1280944) << qint64(0x2d41ff6);
}

void CoreTests::vmcKangdingSampleRegression() {
    QFETCH(QString, name);
    QFETCH(quint64, records);
    QFETCH(qint64, offset);
    const QString path = QString::fromUtf8(PAT_SOURCE_DIR) + "/samples/ha_log/" + name;
    if (!QFileInfo::exists(path)) QSKIP("optional Kangding sample is not present");
    QString error;
    pat::VmcLogInspection inspected;
    pat::VmcLogReader reader;
    QVERIFY2(reader.Inspect(path, inspected, error), qPrintable(error));
    QCOMPARE(inspected.summary.recordCount, records);
    QCOMPARE(inspected.summary.discardedTailRecords, quint64(1));
    QCOMPARE(inspected.summary.discardedTailOffset, offset);
    QCOMPARE(inspected.summary.discardedTailBytes, quint64(QFileInfo(path).size() - offset));
    if (qEnvironmentVariable("PAT_RUN_KANGDING_CONVERSION_TEST") != QStringLiteral("1")) return;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    pat::UnifiedLogWriter writer;
    pat::UnifiedLogWriteOptions options;
    options.timestampUnit = "s";
    options.timestampScale = 1e-9;
    pat::UnifiedLogWriteResult converted;
    const QString bin = dir.filePath("out.patbin"), json = dir.filePath("out.json");
    QVERIFY2(writer.ConvertVmcFiles({path}, bin, json, options, converted, error), qPrintable(error));
    QCOMPARE(converted.sourceRecordCount, records);
    QCOMPARE(converted.discardedTailRecords, quint64(1));
    QCOMPARE(converted.discardedTailBytes, inspected.summary.discardedTailBytes);
    pat::FormatDefinition format;
    QVERIFY2(pat::LoadFormatFromJson(json, format, error), qPrintable(error));
    pat::MixedDataSession session;
    QVERIFY2(session.Open(bin, format, error), qPrintable(error));
    QCOMPARE(session.RecordCount(), inspected.summary.routedRecordCount);
    QVERIFY2(session.LoadSignals({0}, error), qPrintable(error));
}

void CoreTests::vmcTwentyFoldStress() {
    if (qEnvironmentVariable("PAT_RUN_LARGE_VMC_TEST") != QStringLiteral("1")) {
        QSKIP("set PAT_RUN_LARGE_VMC_TEST=1 to run the 20x real-sample stress test");
    }
    const QString sourcePath = QString::fromUtf8(PAT_SOURCE_DIR)
        + QStringLiteral("/samples/0c_vmc/log_151_data_2026_09_18__09_54_15.bin");
    if (!QFileInfo::exists(sourcePath)) QSKIP("optional 0c_vmc sample is not present");
    QStringList sources;
    for (int i = 0; i < 20; ++i) sources.append(sourcePath);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString binPath = dir.filePath(QStringLiteral("stress.patbin"));
    const QString jsonPath = dir.filePath(QStringLiteral("stress.json"));
    pat::UnifiedLogWriteResult result;
    pat::UnifiedLogWriter writer;
    QString error;
    QElapsedTimer timer; timer.start();
    QVERIFY2(writer.ConvertVmcFiles(sources, binPath, jsonPath, {}, result, error),
             qPrintable(error));
    const auto convertMs = timer.elapsed();
    QCOMPARE(result.routedRecordCount, quint64(775964) * 20);
    QCOMPARE(result.sourceRecordCount, quint64(775975) * 20);
    QVERIFY(result.peakBufferedBytes <= qsizetype(32 * 1024 * 1024 + 300));
    QVERIFY(result.outputBytes < quint64(700 * 1024 * 1024));
    pat::FormatDefinition format;
    QVERIFY2(pat::LoadFormatFromJson(jsonPath, format, error), qPrintable(error));
    pat::MixedDataSession session;
    QVERIFY2(session.Open(binPath, format, error), qPrintable(error));
    QCOMPARE(session.RecordCount(), quint64(775964) * 20);
    QCOMPARE(session.RetainedPointCount(), quint64(0));
    QVector<int> fields;
    for (int i = 0; i < int(format.signalFormats.size()); ++i)
        if (format.signalFormats[size_t(i)].name.startsWith(QStringLiteral("ah_nav."))) fields.append(i);
    QVERIFY(fields.size() >= 3);
    constexpr qsizetype budget = 64 * 1024 * 1024;
    session.SetCacheBudgetBytes(budget);
    timer.restart();
    QVERIFY2(session.LoadSignals(fields, error), qPrintable(error));
    const auto overviewMs = timer.elapsed();
    const auto overview = session.LastRead();
    QVERIFY(overview.reduced);
    QVERIFY(session.RetainedPointCount() * sizeof(QPointF) <= quint64(budget));
    QCOMPARE(overview.statistics[fields.first()].count, quint64(16636 * 20));
    const double maxX = session.Statistics().maxX;
    timer.restart();
    QVERIFY2(session.LoadSignals(fields, error, {maxX * 0.499, maxX * 0.5}), qPrintable(error));
    const auto detailMs = timer.elapsed();
    const auto detail = session.LastRead();
    QVERIFY(!detail.reduced);
    QVERIFY(detail.retainedPoints > 0);
    QVERIFY(detail.readBytes < overview.readBytes / 10);
    timer.restart();
    QVERIFY2(session.LoadSignals({}, error, {}, {}, {{{fields[0], fields[1]}, 0},
        {{fields[0], fields[1], fields[2]}, -1}}), qPrintable(error));
    const auto pairedMs = timer.elapsed();
    QVERIFY(session.RetainedPointCount() * sizeof(QPointF) <= quint64(budget));
    QVERIFY(!session.Relations()[0].samples.isEmpty());
    qInfo().nospace() << "20x: records=" << result.routedRecordCount
        << ", outputBytes=" << result.outputBytes << ", convertMs=" << convertMs
        << ", fields=" << fields.size() << ", overviewMs=" << overviewMs
        << ", overviewBytes=" << overview.readBytes << ", overviewPoints=" << overview.retainedPoints
        << ", detailMs=" << detailMs << ", detailBytes=" << detail.readBytes
        << ", detailPoints=" << detail.retainedPoints << ", pairedMs=" << pairedMs
        << ", pairedPoints=" << session.RetainedPointCount();
}

void CoreTests::vmcProvidedSampleRegression() {
    const QString sourcePath = QString::fromUtf8(PAT_SOURCE_DIR)
        + QStringLiteral("/samples/0c_vmc/log_151_data_2026_09_18__09_54_15.bin");
    if (!QFileInfo::exists(sourcePath)) QSKIP("optional 0c_vmc sample is not present");
    pat::VmcLogReader reader;
    pat::VmcSourceHeader header;
    QString error;
    QVERIFY2(reader.ReadHeader(sourcePath, header, error), qPrintable(error));
    QCOMPARE(header.descriptors.size(), 55);
    QCOMPARE(header.dataOffset, qint64(0x2469));
    pat::VmcReadSummary summary;
    QVERIFY2(reader.VisitRecords(sourcePath, header, {}, summary, error), qPrintable(error));
    QCOMPARE(summary.recordCount, quint64(775975));
    QCOMPARE(summary.routedRecordCount, quint64(775964));
    QCOMPARE(summary.metadataRecordCount, quint64(11));
    QCOMPARE(summary.trailingFillBytes, quint64(1497));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString binPath = dir.filePath(QStringLiteral("sample.patbin"));
    const QString jsonPath = dir.filePath(QStringLiteral("sample.json"));
    pat::UnifiedLogWriteResult result;
    pat::UnifiedLogWriter writer;
    QVERIFY2(writer.ConvertVmcFiles({sourcePath}, binPath, jsonPath, {}, result, error),
             qPrintable(error));
    QCOMPARE(result.streamCount, 55);
    QCOMPARE(result.routedRecordCount, quint64(775964));
    QVERIFY(result.outputBytes < quint64(40 * 1024 * 1024));
    QVERIFY(result.peakBufferedBytes <= qsizetype(32 * 1024 * 1024 + 300));

    pat::FormatDefinition format;
    QVERIFY2(pat::LoadFormatFromJson(jsonPath, format, error), qPrintable(error));
    int abz = -1;
    for (int i = 0; i < static_cast<int>(format.signalFormats.size()); ++i) {
        if (format.signalFormats[static_cast<size_t>(i)].name == QStringLiteral("ah_nav.abz")) {
            abz = i;
            break;
        }
    }
    QVERIFY(abz >= 0);
    pat::MixedDataSession session;
    QVERIFY2(session.Open(binPath, format, error), qPrintable(error));
    QCOMPARE(session.RecordCount(), quint64(775964));
    QVERIFY2(session.LoadSignals({abz}, error), qPrintable(error));
    QCOMPARE(session.Series()[abz].samples.size(), 16636);
    QVERIFY(qAbs(session.Series()[abz].samples.first().y() - (-9.75662)) < 1e-4);
}

void CoreTests::vmcHaSampleRegression() {
    const QString sourcePath = QString::fromUtf8(PAT_SOURCE_DIR)
        + QStringLiteral("/samples/ha_log/log_203_data_2026_09_22__11_16_12.bin");
    if (!QFileInfo::exists(sourcePath)) QSKIP("optional HA sample is not present");
    pat::VmcLogReader reader;
    pat::VmcLogInspection inspection;
    QString error;
    QVERIFY2(reader.Inspect(sourcePath, inspection, error), qPrintable(error));
    QCOMPARE(inspection.sourceBytes, qint64(333585314));
    QCOMPARE(inspection.descriptorCount, 55);
    QCOMPARE(inspection.fieldCount, 587);
    QCOMPARE(inspection.activeStreamCount, 47);
    QCOMPARE(inspection.summary.recordCount, quint64(9114441));
    QCOMPARE(inspection.summary.routedRecordCount, quint64(9114297));
    QCOMPARE(inspection.summary.metadataRecordCount, quint64(144));
    QCOMPARE(inspection.summary.terminalMarkerBytes, quint64(13));
    QCOMPARE(inspection.summary.trailingFillBytes, quint64(921));
    QCOMPARE(inspection.estimatedConvertedDataBytes, quint64(351800531));
    if (qEnvironmentVariable("PAT_RUN_HA_CONVERSION_TEST") != QStringLiteral("1")) return;

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString binPath = dir.filePath(QStringLiteral("ha-sample.patbin"));
    const QString jsonPath = dir.filePath(QStringLiteral("ha-sample.json"));
    pat::UnifiedLogWriteOptions options;
    options.timestampUnit = QStringLiteral("s");
    options.timestampScale = 1e-9;
    pat::UnifiedLogWriteResult result;
    pat::UnifiedLogWriter writer;
    QVERIFY2(writer.ConvertVmcFiles({sourcePath}, binPath, jsonPath, options, result, error),
             qPrintable(error));
    QCOMPARE(result.streamCount, 55);
    QCOMPARE(result.sourceRecordCount, quint64(9114441));
    QCOMPARE(result.routedRecordCount, quint64(9114297));
    QCOMPARE(result.metadataRecordCount, quint64(144));
    QCOMPARE(result.terminalMarkerBytes, quint64(13));
    QCOMPARE(result.trailingFillBytes, quint64(921));

    pat::FormatDefinition format;
    QVERIFY2(pat::LoadFormatFromJson(jsonPath, format, error), qPrintable(error));
    QVERIFY(format.timestampScaleKnown);
    QCOMPARE(format.timestampUnit, QStringLiteral("s"));
    QCOMPARE(format.timestampScale, 1e-9);
    pat::MixedDataSession session;
    QVERIFY2(session.Open(binPath, format, error), qPrintable(error));
    QCOMPARE(session.RecordCount(), quint64(9114297));
}

void CoreTests::aoaMixedRoutesAndTimeScale() {
    QTemporaryDir dir;
    QByteArray bytes(84, '\0');
    const auto describe = [&](const QByteArray& topic, const QByteArray& fields) {
        bytes += QByteArray::fromHex("a5002301");
        bytes += topic.leftJustified(16, '\0');
        AppendLittle<quint16>(bytes, fields.size());
        bytes += fields;
    };
    describe("alpha", "x@i16_5e-2");
    describe("beta", "x@i16_5e-2");
    describe("unique", "n@u8");
    describe("other", "y@u32");
    describe("conflict", "z@i32");
    const auto frame = [&](quint32 time, const QByteArray& payload) {
        bytes += QByteArray::fromHex("5a112301");
        AppendLittle(bytes, time);
        bytes += char(payload.size());
        bytes += payload;
    };
    const int firstOffset = bytes.size();
    frame(1000, QByteArray::fromHex("d8ff"));
    bytes += QByteArray::fromHex("995aff"); // False sync before two valid AOA records.
    frame(1001, QByteArray::fromHex("07"));
    frame(1002, QByteArray::fromHex("01020304"));
    const QString aoa = dir.filePath("aoa.bin"), ha = dir.filePath("ha.bin");
    QFile file(aoa);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
    file.close();
    file.setFileName(ha);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QVERIFY(file.write(SyntheticVmcLog(2)) > 0);
    file.close();
    QString error;
    pat::VmcLogInspection inspection;
    QVERIFY2(pat::VmcLogReader().Inspect(aoa, inspection, error), qPrintable(error));
    QCOMPARE(inspection.descriptorCount, 5);
    QCOMPARE(inspection.summary.ambiguousRecords, 2ULL);
    QCOMPARE(inspection.summary.skippedRegions, 1ULL);
    QCOMPARE(inspection.summary.skippedBytes, 3ULL);
    pat::UnifiedLogWriteOptions options;
    options.automaticTimeScale = true;
    for (const auto& paths : {QStringList{aoa}, QStringList{aoa, ha}}) {
        pat::UnifiedLogWriteResult result;
        QVERIFY2(pat::UnifiedLogWriter().ConvertVmcFiles(paths, dir.filePath("out.patbin"),
            dir.filePath("out.json"), options, result, error), qPrintable(error));
        pat::FormatDefinition format;
        QVERIFY2(pat::LoadFormatFromJson(result.jsonPath, format, error), qPrintable(error));
        QCOMPARE(format.timestampScale, paths.size() == 1 ? 1e-3 : 1e-9);
        pat::MixedDataSession session;
        QVERIFY2(session.Open(result.binaryPath, format, error), qPrintable(error));
        const auto read = [&](const QString& name, double expectedTime, double expectedValue) {
            int index = 0;
            while (index < int(format.signalFormats.size()) && format.signalFormats[index].name != name) ++index;
            QVERIFY2(index < int(format.signalFormats.size()), qPrintable(name));
            QVERIFY2(session.LoadSignals({index}, error), qPrintable(error));
            QCOMPARE(session.Series()[index].samples.size(), 1);
            const auto point = session.Series()[index].samples.first();
            QVERIFY(std::abs(point.x() - expectedTime) < 1e-12);
            QCOMPARE(point.y(), expectedValue);
        };
        read("来源待定 (alpha / beta).x", 0, -2.0);
        read("来源待定 (alpha / beta).source_file_offset", 0, firstOffset);
        read("unique.n", 0.001, 7);
        read("来源待定 (other / conflict).byte_3", 0.002, 4);
    }
}

void CoreTests::vmcReaderAndUnifiedRoundTrip() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourcePath = dir.filePath(QStringLiteral("source.bin"));
    QFile source(sourcePath);
    QVERIFY(source.open(QIODevice::WriteOnly));
    const QByteArray sourceBytes = SyntheticVmcLog(5);
    QCOMPARE(source.write(sourceBytes), qint64(sourceBytes.size()));
    source.close();

    pat::VmcLogReader sourceReader;
    pat::VmcSourceHeader header;
    QString error;
    QVERIFY2(sourceReader.ReadHeader(sourcePath, header, error), qPrintable(error));
    QCOMPARE(header.descriptors.size(), 1);
    QCOMPARE(header.descriptors[0].payloadLength, 11);
    QCOMPARE(header.descriptors[0].fields.size(), 3);
    QCOMPARE(header.descriptors[0].fields[2].valueType, QStringLiteral("uint64"));
    pat::VmcReadSummary sourceSummary;
    QVERIFY2(sourceReader.VisitRecords(sourcePath, header, {}, sourceSummary, error), qPrintable(error));
    QCOMPARE(sourceSummary.recordCount, quint64(6));
    QCOMPARE(sourceSummary.routedRecordCount, quint64(5));
    QCOMPARE(sourceSummary.metadataRecordCount, quint64(1));
    QCOMPARE(sourceSummary.terminalMarkerBytes, quint64(0));
    QCOMPARE(sourceSummary.trailingFillBytes, quint64(17));
    pat::VmcLogInspection sourceInspection;
    QVERIFY2(sourceReader.Inspect(sourcePath, sourceInspection, error), qPrintable(error));
    QCOMPARE(sourceInspection.descriptorCount, 1);
    QCOMPARE(sourceInspection.fieldCount, 3);
    QCOMPARE(sourceInspection.activeStreamCount, 1);
    QCOMPARE(sourceInspection.summary.recordCount, quint64(6));
    QCOMPARE(sourceInspection.estimatedConvertedDataBytes, quint64(5 * (15 + 11)));

    const QString binPath = dir.filePath(QStringLiteral("unified.patbin"));
    const QString jsonPath = dir.filePath(QStringLiteral("unified.json"));
    pat::UnifiedLogWriteResult writeResult;
    pat::UnifiedLogWriter writer;
    QVERIFY2(writer.ConvertVmcFiles({sourcePath}, binPath, jsonPath, {}, writeResult, error),
             qPrintable(error));
    QCOMPARE(writeResult.routedRecordCount, quint64(5));
    QCOMPARE(writeResult.metadataRecordCount, quint64(1));
    QCOMPARE(writeResult.streamCount, 1);
    QVERIFY(writeResult.outputBytes < quint64(sourceBytes.size() + 1024));

    pat::FormatDefinition formatDefinition;
    QVERIFY2(pat::LoadFormatFromJson(jsonPath, formatDefinition, error), qPrintable(error));
    QVERIFY(formatDefinition.IsIndexedMixed());
    QCOMPARE(formatDefinition.signalFormats.size(), size_t(3));
    QCOMPARE(formatDefinition.signalFormats[0].name, QStringLiteral("sensor.temp"));
    QCOMPARE(formatDefinition.signalFormats[0].DisplayName(), QStringLiteral("temp"));
    QCOMPARE(formatDefinition.signalFormats[0].QualifiedDisplayName(),
             QStringLiteral("SENSOR [0X0123] - temp"));
    pat::MixedDataSession session;
    QVERIFY2(session.Open(binPath, formatDefinition, error), qPrintable(error));
    QCOMPARE(session.RecordCount(), quint64(5));
    QVERIFY2(session.LoadSignals({0, 1, 2}, error), qPrintable(error));
    QCOMPARE(session.Series()[0].name, QStringLiteral("SENSOR [0X0123] - temp"));
    QCOMPARE(session.Series()[0].samples.size(), 5);
    QCOMPARE(session.Series()[0].samples[0], QPointF(0, -100));
    QCOMPARE(session.Series()[1].samples[4], QPointF(40, 4));
    QCOMPARE(session.Series()[2].samples[0].y(), 9000000000.0);

    const QString preservedBin = dir.filePath(QStringLiteral("preserved.patbin"));
    QFile oldOutput(preservedBin);
    QVERIFY(oldOutput.open(QIODevice::WriteOnly));
    QCOMPARE(oldOutput.write("previous"), qint64(8));
    oldOutput.close();
    QFile invalidParent(dir.filePath(QStringLiteral("not-a-directory")));
    QVERIFY(invalidParent.open(QIODevice::WriteOnly));
    invalidParent.close();
    pat::UnifiedLogWriteResult failedResult;
    QVERIFY(!writer.ConvertVmcFiles(
        {sourcePath}, preservedBin,
        dir.filePath(QStringLiteral("not-a-directory/result.json")), {},
        failedResult, error));
    QVERIFY(oldOutput.open(QIODevice::ReadOnly));
    QCOMPARE(oldOutput.readAll(), QByteArrayLiteral("previous"));

    QByteArray terminalSourceBytes = SyntheticVmcLog(2, false);
    terminalSourceBytes.chop(17);
    terminalSourceBytes.append(char(0x5A));
    terminalSourceBytes.append(char(0xA4));
    AppendLittle<quint16>(terminalSourceBytes, 0x0123);
    terminalSourceBytes.append(QByteArray(9, char(0xFF)));  // timestamp + payload length
    terminalSourceBytes.append(QByteArray(31, char(0xFF)));
    const QString terminalSourcePath = dir.filePath(QStringLiteral("terminal-source.bin"));
    QFile terminalSource(terminalSourcePath);
    QVERIFY(terminalSource.open(QIODevice::WriteOnly));
    QCOMPARE(terminalSource.write(terminalSourceBytes), qint64(terminalSourceBytes.size()));
    terminalSource.close();
    pat::VmcSourceHeader terminalHeader;
    QVERIFY2(sourceReader.ReadHeader(terminalSourcePath, terminalHeader, error), qPrintable(error));
    pat::VmcReadSummary terminalSummary;
    QVERIFY2(sourceReader.VisitRecords(terminalSourcePath, terminalHeader, {}, terminalSummary, error),
             qPrintable(error));
    QCOMPARE(terminalSummary.recordCount, quint64(2));
    QCOMPARE(terminalSummary.routedRecordCount, quint64(2));
    QCOMPARE(terminalSummary.terminalMarkerBytes, quint64(13));
    QCOMPARE(terminalSummary.trailingFillBytes, quint64(31));

    pat::UnifiedLogWriteOptions terminalOptions;
    terminalOptions.timestampUnit = QStringLiteral("s");
    terminalOptions.timestampScale = 1e-9;
    pat::UnifiedLogWriteResult terminalResult;
    const QString terminalBin = dir.filePath(QStringLiteral("terminal.patbin"));
    const QString terminalJson = dir.filePath(QStringLiteral("terminal.json"));
    QVERIFY2(writer.ConvertVmcFiles({terminalSourcePath}, terminalBin, terminalJson,
                                    terminalOptions, terminalResult, error), qPrintable(error));
    QCOMPARE(terminalResult.routedRecordCount, quint64(2));
    QCOMPARE(terminalResult.terminalMarkerBytes, quint64(13));
    QCOMPARE(terminalResult.trailingFillBytes, quint64(31));
    pat::FormatDefinition terminalFormat;
    QVERIFY2(pat::LoadFormatFromJson(terminalJson, terminalFormat, error), qPrintable(error));
    QVERIFY(terminalFormat.timestampScaleKnown);
    QCOMPARE(terminalFormat.timestampUnit, QStringLiteral("s"));
    QCOMPARE(terminalFormat.timestampScale, 1e-9);

    const QString malformedTailPath = dir.filePath(QStringLiteral("malformed-tail.bin"));
    QFile malformedTail(malformedTailPath);
    QVERIFY(malformedTail.open(QIODevice::WriteOnly));
    terminalSourceBytes.append(char(0x00));
    QCOMPARE(malformedTail.write(terminalSourceBytes), qint64(terminalSourceBytes.size()));
    malformedTail.close();
    pat::VmcSourceHeader malformedHeader;
    QVERIFY2(sourceReader.ReadHeader(malformedTailPath, malformedHeader, error), qPrintable(error));
    QVERIFY(!sourceReader.VisitRecords(malformedTailPath, malformedHeader, {}, terminalSummary, error));
    QVERIFY(error.contains(QStringLiteral("非 FF")));

    const QString multiBin = dir.filePath(QStringLiteral("multi.patbin"));
    const QString multiJson = dir.filePath(QStringLiteral("multi.json"));
    pat::UnifiedLogWriteResult multiResult;
    QVERIFY2(writer.ConvertVmcFiles({sourcePath, sourcePath}, multiBin, multiJson, {},
                                    multiResult, error), qPrintable(error));
    pat::FormatDefinition multiFormat;
    QVERIFY2(pat::LoadFormatFromJson(multiJson, multiFormat, error), qPrintable(error));
    pat::MixedDataSession multiSession;
    QVERIFY2(multiSession.Open(multiBin, multiFormat, error), qPrintable(error));
    QCOMPARE(multiSession.RecordCount(), quint64(10));
    QVERIFY2(multiSession.LoadSignals({0}, error), qPrintable(error));
    QCOMPARE(multiSession.Series()[0].samples.size(), 11);
    QVERIFY(std::isnan(multiSession.Series()[0].samples[5].y()));
    QVERIFY(multiSession.Series()[0].samples[6].x()
            > multiSession.Series()[0].samples[4].x());

    QFile corrupt(multiBin);
    QVERIFY(corrupt.open(QIODevice::ReadWrite));
    QVERIFY(corrupt.seek(64 + 56 + 15));
    char byte = 0;
    QCOMPARE(corrupt.read(&byte, 1), qint64(1));
    QVERIFY(corrupt.seek(64 + 56 + 15));
    byte ^= 0x01;
    QCOMPARE(corrupt.write(&byte, 1), qint64(1));
    corrupt.close();
    pat::MixedDataSession corruptSession;
    QVERIFY2(corruptSession.Open(multiBin, multiFormat, error), qPrintable(error));
    QVERIFY(!corruptSession.LoadSignals({0}, error));
    QVERIFY(error.contains(QStringLiteral("校验失败")));
}

void CoreTests::indexedFixedRecordsAndCrossStreamPairing() {
    QCOMPARE(pat::LogCrc32(QByteArrayView("123456789", 9)), quint32(0xcbf43926));
    QTemporaryDir dir;
    const QString path = dir.filePath("fixed.bin");
    QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly));
    QByteArray records;
    for (int i = 0; i < 400000; ++i) {
        AppendLittle<quint32>(records, quint32(i));
        AppendLittle<quint32>(records, quint32(i * 2));
    }
    QCOMPARE(file.write(records), qint64(records.size())); file.close();
    pat::FormatDefinition format;
    QString error;
    QVERIFY2(pat::LoadFormatFromJsonData(R"({"record_size":8,"signals":[
        {"name":"A","byte_offset":0,"value_type":"uint32","time_scale":1},
        {"name":"B","byte_offset":4,"value_type":"uint32","time_scale":2}]})", format, error), qPrintable(error));
    pat::IndexedMixedReader reader;
    QVERIFY2(reader.Open(path, format, error), qPrintable(error));
    QCOMPARE(reader.RecordCount(), quint64(400000));
    QCOMPARE(reader.MaxX(), 799998.0);
    pat::MixedReadResult result;
    QVERIFY2(reader.ReadSignals({0,1}, 4 * 1024 * 1024, result, error, {100, 110}), qPrintable(error));
    QCOMPARE(result.series[0].samples.size(), 11);
    QCOMPARE(result.series[1].samples.size(), 6);
    QCOMPARE(result.series[0].samples[0], QPointF(100,100));
    QCOMPARE(result.series[1].samples[0], QPointF(100,100));
    QVERIFY(!result.reduced);
    QVERIFY2(reader.ReadAlignedSignals({0,1}, 128*1024, result, error, {100,110}, {}, 0), qPrintable(error));
    QCOMPARE(result.relation.samples.size(), 6);
    for (const auto& point : result.relation.samples) QCOMPARE(point.y(), 0.0);
    // Spatial pairing still uses record order for legacy columns with different time_scale.
    QVERIFY2(reader.ReadAlignedSignals({0,1}, 128*1024, result, error), qPrintable(error));
    for (int i = 0; i < result.series[0].samples.size(); ++i)
        QCOMPARE(result.series[1].samples[i].y(), result.series[0].samples[i].y()*2);
    QVector<pat::Series> fixedDerived;
    pat::MixedReadResult fixedStats;
    QVERIFY2(reader.ReadDerivedGraph({{{0,1}, 0, false, false, {2,10}, {}},
                                     {{-1,0}, 0, false, false, {}, {}}},
        32*1024*1024, fixedDerived, fixedStats, error, {100,110}), qPrintable(error));
    QCOMPARE(fixedDerived[1].samples.size(), 6);
    for (const auto& point : fixedDerived[1].samples) QCOMPARE(point.y(), 10.0);
    const QVector<pat::MixedAlignment> sparseGraph{
        {{0,1}, int(pat::SeriesOperation::Divide), false, false, {2,0}, {}, true},
        {{-1,0}, int(pat::SeriesOperation::Multiply), false, false, {}, {}, true}
    };
    QVERIFY2(reader.ReadDerivedGraph(sparseGraph, 32*1024*1024, fixedDerived, fixedStats,
                                    error, {100,105}), qPrintable(error));
    QCOMPARE(fixedDerived[0].samples, (QVector<QPointF>{{100,2},{102,2},{104,2}}));
    QCOMPARE(fixedDerived[1].samples, (QVector<QPointF>{{100,200},{102,204},{104,208}}));

    const QByteArray single = SyntheticVmcLog(10000, false);
    const int headerSize = 84 + 22 + QByteArray("temp@i16,count@u8,energy@u64").size();
    QByteArray secondDescriptor = single.mid(84, headerSize-84);
    secondDescriptor[2] = char(0x24);
    QByteArray mixed = single.left(headerSize) + secondDescriptor;
    for (int i = 0; i < 10000; ++i) {
        QByteArray record = single.mid(headerSize+i*24, 24);
        mixed += record;
        if (i % 2 == 0) { record[2] = char(0x24); mixed += record; }
    }
    const QString vmc = dir.filePath("source.bin");
    QFile source(vmc); QVERIFY(source.open(QIODevice::WriteOnly));
    source.write(mixed); source.close();
    pat::UnifiedLogWriter writer; pat::UnifiedLogWriteResult written;
    const QString bin = dir.filePath("mixed.patbin"), json = dir.filePath("mixed.json");
    QVERIFY2(writer.ConvertVmcFiles({vmc}, bin, json, {}, written, error), qPrintable(error));
    QVERIFY2(pat::LoadFormatFromJson(json, format, error), qPrintable(error));
    QVERIFY2(reader.Open(bin, format, error), qPrintable(error));
    QVERIFY2(reader.ReadAlignedSignals({0,3}, 128*1024, result, error, {}, {}, 0), qPrintable(error));
    QCOMPARE(result.decodedRecords, quint64(5000));
    QVERIFY(result.reduced);
    for (const auto& point : result.relation.samples) QCOMPARE(point.y(), 0.0);
    QVERIFY2(reader.ReadAlignedSignals({0,3}, 128*1024, result, error, {100,200}, {}, 0), qPrintable(error));
    QCOMPARE(result.relation.samples.size(), 6);
    QVERIFY(!result.reduced);
    QVERIFY2(reader.ReadAlignedSignals({0,3}, 128*1024, result, error, {}, {}, 0, true), qPrintable(error));
    QCOMPARE(result.decodedRecords, quint64(10000));
    QVERIFY(result.reduced);
    QVERIFY(result.retainedPoints * qsizetype(sizeof(QPointF)) <= 128*1024);
    QVERIFY2(reader.ReadAlignedSignals({0,3}, 128*1024, result, error, {100,200}, {}, 0, true), qPrintable(error));
    QCOMPARE(result.relation.samples.size(), 11);
    QVERIFY(!result.reduced);
    for (const auto& point : result.relation.samples) QCOMPARE(point.y(), 0.0);
    // Distinct raw timestamps beyond double's integer precision must never join.
    QByteArray precise = single.left(headerSize) + secondDescriptor;
    for (int i = 0; i < 100; ++i) {
        QByteArray record = single.mid(headerSize+i*24, 24);
        const quint64 time = (quint64{1} << 60) + quint64(i) * 10;
        qToBigEndian<quint64>(time, record.data()+4);
        precise += record;
        record[2] = char(0x24);
        qToBigEndian<quint64>(time+1, record.data()+4);
        precise += record;
    }
    const QString preciseSource = dir.filePath("precise.bin");
    QFile preciseFile(preciseSource); QVERIFY(preciseFile.open(QIODevice::WriteOnly));
    preciseFile.write(precise); preciseFile.close();
    const QString preciseBin = dir.filePath("precise.patbin"), preciseJson = dir.filePath("precise.json");
    QVERIFY2(writer.ConvertVmcFiles({preciseSource}, preciseBin, preciseJson, {}, written, error), qPrintable(error));
    QVERIFY2(pat::LoadFormatFromJson(preciseJson, format, error), qPrintable(error));
    QVERIFY2(reader.Open(preciseBin, format, error), qPrintable(error));
    QVERIFY2(reader.ReadAlignedSignals({0,3}, 128*1024, result, error, {}, {}, 0), qPrintable(error));
    QCOMPARE(result.decodedRecords, quint64(0));
    QVERIFY(result.relation.samples.isEmpty());
    // Offset streams: strict pairing is empty, interpolation uses original ticks,
    // even beyond double's integer precision. B[i] is delayed by one tick.
    QVERIFY2(reader.ReadAlignedSignals({0,3}, 128*1024, result, error, {}, {}, 0, true), qPrintable(error));
    QCOMPARE(result.relation.samples.size(), 100);
    QVERIFY(std::isnan(result.relation.samples.first().y())); // no left extrapolation
    for (int i = 1; i < 100; ++i) {
        // Synthetic temp is linear in record number: interpolate 90% toward B[i].
        const auto actual = result.relation.samples[i];
        QVERIFY(std::isfinite(actual.y()));
        QVERIFY(std::abs(actual.y() - 0.1) < 1e-9);
    }
    const auto full = result.relation.samples;
    const double edge = full[50].x();
    QVERIFY2(reader.ReadAlignedSignals({0,3}, 128*1024, result, error, {edge, edge}, {}, 0, true), qPrintable(error));
    QCOMPARE(result.relation.samples.size(), 1);
    QCOMPARE(result.relation.samples.first(), full[50]); // B brackets outside window
    QVERIFY(!reader.ReadAlignedSignals({0,3}, 128*1024, result, error, {}, [] { return true; }, 0, true));
    QVERIFY(!reader.ReadAlignedSignals({0,3}, 128*1024, result, error, {}, [] { return true; }, 0));

    pat::MixedDataSession session;
    QVERIFY(session.Open(preciseBin, format, error));
    QVERIFY(session.LoadSignals({}, error, {}, {}, {{{0,3}, 0, false}}));
    QVERIFY(session.Relations().first().samples.isEmpty());

    QVERIFY(reader.ReadAlignedSignals({0,3}, 128*1024, result, error, {}, {}, 0, false, true));
    const auto held = result.relation.samples;
    QVERIFY(std::isnan(held.first().y()));
    QCOMPARE(held[1], QPointF(1, 0));
    QCOMPARE(held[2], QPointF(10, 0));
    QCOMPARE(held[3], QPointF(10, 1));
    // Equal counts in the overlap choose A, and the preceding B is from the same segment.
    const QVector<pat::MixedAlignment> sparseProduct{
        {{0,3}, int(pat::SeriesOperation::Multiply), false, false, {}, {}, true}
    };
    QVERIFY2(session.LoadSignals({}, error, {9,22}, {}, sparseProduct), qPrintable(error));
    QCOMPARE(session.Relations().first().samples,
             (QVector<QPointF>{{10,9900},{20,9702}}));
    QVERIFY(reader.ReadAlignedSignals({0,3}, 128*1024, result, error, {500,505}, {}, 0, false, true));
    QCOMPARE(result.relation.samples.first(), QPointF(500, 1));
    QCOMPARE(result.relation.samples.last(), QPointF(501, 0));
    QVERIFY(session.LoadSignals({}, error, {}, {}, {{{0,3}, 0, true}}));
    QCOMPARE(session.Relations().first().samples.size(), 100);
    QVERIFY(session.LoadSignals({}, error, {}, {}, {{{0,3}, 0, false}}));
    QVERIFY(session.Relations().first().samples.isEmpty());

    const QString segmentedBin = dir.filePath("segments.patbin"), segmentedJson = dir.filePath("segments.json");
    QVERIFY(writer.ConvertVmcFiles({preciseSource, preciseSource}, segmentedBin, segmentedJson, {}, written, error));
    QVERIFY(pat::LoadFormatFromJson(segmentedJson, format, error));
    QVERIFY(reader.Open(segmentedBin, format, error));
    QVERIFY(reader.ReadAlignedSignals({0,3}, 128*1024, result, error, {}, {}, 0, true));
    QCOMPARE(std::count_if(result.relation.samples.begin(), result.relation.samples.end(),
        [](const QPointF& p) { return std::isfinite(p.y()); }), 198);
    QCOMPARE(result.relation.samples.size(), 201); // two unmatched starts and a segment break

    QVector<pat::MixedAlignment> graph{
        {{0,3}, 0, true, false, {2,10}, {}},
        {{-1,0}, 0, false, false, {}, {}},
        {{-2,-1}, 1, false, true, {2,0}, {0,0}}
    };
    QVector<pat::Series> temporary;
    pat::MixedReadResult graphStats;
    QVERIFY2(reader.ReadDerivedGraph(graph, 16*1024*1024, temporary, graphStats, error), qPrintable(error));
    QCOMPARE(temporary.size(), 3);
    int finite = 0;
    for (const auto& p : temporary[1].samples) if (std::isfinite(p.y())) {
        ++finite; QVERIFY(std::abs(p.y() - 10.1) < 1e-9);
    }
    QCOMPARE(finite, 198); // no interpolation across source-segment boundaries
    for (const auto& p : temporary[2].samples) if (std::isfinite(p.y())) QVERIFY(std::abs(p.y() - 20.2) < 1e-9);
    QVERIFY2(reader.ReadDerivedGraph(graph, 16*1024*1024, temporary, graphStats, error, {500,500}), qPrintable(error));
    QCOMPARE(temporary[1].samples.size(), 1);
    QVERIFY(std::abs(temporary[1].samples.first().y() - 10.1) < 1e-9);
    QVERIFY(!reader.ReadDerivedGraph(graph, 16*1024*1024, temporary, graphStats, error, {}, [] { return true; }));
    graph[0].indices[0] = -1;
    QVERIFY(!reader.ReadDerivedGraph(graph, 16*1024*1024, temporary, graphStats, error));
    graph[0].indices[0] = 0;
    QVERIFY(session.Open(segmentedBin, format, error));
    QVERIFY2(session.LoadSignals({}, error, {500,500}, {}, graph), qPrintable(error));
    QVERIFY(std::abs(session.Relations()[1].samples.first().y() - 10.1) < 1e-9);
    graph[0].leftTransform.offset = 20;
    QVERIFY2(session.LoadSignals({}, error, {500,500}, {}, graph), qPrintable(error));
    QVERIFY(std::abs(session.Relations()[1].samples.first().y() - 20.1) < 1e-9); // cache key includes coefficients

}

void CoreTests::widePlotCsvRetainsOriginalSamples() {
    QByteArray bytes;
    QBuffer output(&bytes);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QString error;
    quint64 rows = 0;
    const quint64 epoch = quint64(1) << 60;
    const auto produce = [&](const pat::IndexedMixedReader::SampleSink& add, QString&) {
        // Column two can be produced first. Adjacent raw ticks remain separate
        // even when their displayed floating-point times are equal.
        return add(1, 500, 20, 0, epoch + 1)
            && add(1, 1000, 21, 0, epoch + 2)
            && add(0, 500, 10, 0, epoch)
            && add(0, 1000, 11, 0, epoch + 2)
            && add(0, 1000, 12, 0, epoch + 2);
    };
    QVERIFY2(pat::WritePlotCsv(output, {QStringLiteral("A,\"x\""), QStringLiteral("B"), QStringLiteral("C")},
                             QStringLiteral("ms"), true, produce, rows, error), qPrintable(error));
    QCOMPARE(rows, quint64(4));
    QCOMPARE(bytes, QByteArray("\"A,\"\"x\"\"\",\"B\",\"C\",\"time_s\"\r\n"
                               "10,,,0.5\r\n,20,,0.5\r\n11,21,,1\r\n12,,,1\r\n"));
    output.close();
    bytes.clear();
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY2(pat::WritePlotCsv(output, {QStringLiteral("A"), QStringLiteral("B")}, QStringLiteral("sample"),
                             false, [](const auto& add, QString&) {
        for (int i = 0; i < 2000; ++i)
            if (!add(0, i, i, 0, 0)) return false;
        return add(1, 1024, 1, 0, 0) && add(1, 2000, 2, 0, 0);
    }, rows, error), qPrintable(error));
    QCOMPARE(rows, quint64(2001));
    QVERIFY(bytes.contains("1023,,1023\r\n1024,1,1024\r\n1025,,1025\r\n"));
    QVERIFY(bytes.endsWith(",2,2000\r\n"));
    output.close();
    bytes.clear();
    QVERIFY(output.open(QIODevice::WriteOnly));
    QVERIFY2(pat::WritePlotCsv(output, {"A1", "B1", "A2"}, "s", true,
        [](const auto& add, QString&) {
            return add(0, 1, 10, 0, 1) && add(2, 1, 11, 0, 1)
                && add(1, 2, 20, 0, 2) && add(1, 3, 21, 0, 3);
        }, rows, error, {}, {"a", "b", "a"}, {"A", "B", "A"}), qPrintable(error));
    QCOMPARE(rows, quint64(2));
    QCOMPARE(bytes, QByteArray("\"A1\",\"A2\",\"A - time_s\",\"B1\",\"B - time_s\"\r\n"
                               "10,11,1,20,2\r\n,,,21,3\r\n"));
}

void CoreTests::mixedWindowQueriesAndAlignment() {
    QTemporaryDir dir;
    const QString sourcePath = dir.filePath("input.bin");
    QFile source(sourcePath);
    QVERIFY(source.open(QIODevice::WriteOnly));
    source.write(SyntheticVmcLog(100000, false));
    source.close();
    pat::UnifiedLogWriteOptions options;
    options.targetChunkBytes = 64 * 1024;
    pat::UnifiedLogWriteResult written;
    pat::UnifiedLogWriter writer;
    QString error;
    const QString bin = dir.filePath("data.patbin"), json = dir.filePath("data.json");
    QVERIFY2(writer.ConvertVmcFiles({sourcePath}, bin, json, options, written, error), qPrintable(error));
    pat::FormatDefinition format;
    QVERIFY2(pat::LoadFormatFromJson(json, format, error), qPrintable(error));
    pat::IndexedMixedReader reader;
    QVERIFY2(reader.Open(bin, format, error), qPrintable(error));
    pat::MixedReadResult window;
    QVERIFY2(reader.ReadSignals({0, 1}, 4 * 1024 * 1024, window, error, {10000, 10100}), qPrintable(error));
    QCOMPARE(window.decodedRecords, quint64(11));
    QCOMPARE(window.series[0].samples.first(), QPointF(10000, -100));
    QCOMPARE(window.series[0].samples.last(), QPointF(10100, -90));
    QCOMPARE(window.statistics[0].count, quint64(11));
    QCOMPARE(window.statistics[0].min, -100.0);
    QCOMPARE(window.statistics[0].max, -90.0);
    QVERIFY(window.readChunks < quint64(reader.Index().size()));
    QVERIFY(window.readBytes < quint64(QFileInfo(bin).size()) / 10);
    QVERIFY(!window.reduced);
    pat::MixedReadResult unchanged = window;
    QVERIFY(!reader.ReadSignals({0}, 4 * 1024 * 1024, window, error, {}, [] { return true; }));
    QCOMPARE(window.series[0].samples, unchanged.series[0].samples);

    pat::MixedDataSession session;
    QVERIFY2(session.Open(bin, format, error), qPrintable(error));
    session.SetCacheBudgetBytes(4 * 1024 * 1024);
    QVERIFY2(session.LoadSignals({0, 1, 2}, error), qPrintable(error));
    QVERIFY(session.LastRead().reduced);
    session.SetCacheBudgetBytes(128 * 1024 * 1024);
    QVERIFY2(session.LoadSignals({0, 1, 2}, error), qPrintable(error));
    QVERIFY(!session.LastRead().reduced);
    QCOMPARE(session.Series()[0].samples.size(), 100000);
    QVERIFY2(session.LoadSignals({0, 1, 2}, error, {10000, 10100}), qPrintable(error));
    QCOMPARE(session.Series()[0].samples.size(), 11);
    QCOMPARE(session.Statistics().maxX, 999990.0); // zoom does not shrink global bounds
    QVERIFY2(session.Open(bin, format, error), qPrintable(error));
    QVERIFY(session.Series()[0].samples.isEmpty()); // same-size reopen must clear old samples

    pat::MixedReadResult aligned;
    QVERIFY2(reader.ReadAlignedSignals({0, 1}, 128 * 1024, aligned, error, {}, {}, 0), qPrintable(error));
    QVERIFY(aligned.reduced);
    QCOMPARE(aligned.decodedRecords, quint64(100000));
    QCOMPARE(aligned.series[0].samples.size(), aligned.series[1].samples.size());
    QCOMPARE(aligned.relation.samples.size(), aligned.series[0].samples.size());
    double expectedMin = 1e9, expectedMax = -1e9;
    for (int i = 0; i < 100000; ++i) {
        const double v = (i % 200 - 100) - (i & 255);
        expectedMin = std::min(expectedMin, v); expectedMax = std::max(expectedMax, v);
    }
    double actualMin = 1e9, actualMax = -1e9;
    for (int i = 0; i < aligned.relation.samples.size(); ++i) {
        const auto& left = aligned.series[0].samples[i];
        const auto& right = aligned.series[1].samples[i];
        QCOMPARE(left.x(), right.x());
        QCOMPARE(aligned.relation.samples[i], QPointF(left.x(), left.y() - right.y()));
        actualMin = std::min(actualMin, aligned.relation.samples[i].y());
        actualMax = std::max(actualMax, aligned.relation.samples[i].y());
    }
    QCOMPARE(actualMin, expectedMin); QCOMPARE(actualMax, expectedMax);
    QVERIFY(aligned.retainedPoints * sizeof(QPointF) < quint64(128 * 1024));
    QVector<pat::MixedAlignment> expression{
        {{0,1}, 0, false, false, {}, {}},
        {{-1,1}, 0, false, false, {}, {}}
    };
    QVector<pat::Series> computed;
    pat::MixedReadResult expressionStats;
    QVERIFY2(reader.ReadDerivedGraph(expression, 4*1024*1024, computed, expressionStats, error), qPrintable(error));
    QVERIFY(expressionStats.reduced);
    expectedMin = 1e9; expectedMax = -1e9;
    for (int i = 0; i < 100000; ++i) {
        const double v = (i % 200 - 100) - 2 * (i & 255);
        expectedMin = std::min(expectedMin, v); expectedMax = std::max(expectedMax, v);
    }
    actualMin = 1e9; actualMax = -1e9;
    for (const auto& point : computed[1].samples) {
        const int i = qRound(point.x() / 10);
        QCOMPARE(point.y(), double((i % 200 - 100) - 2 * (i & 255)));
        actualMin = std::min(actualMin, point.y()); actualMax = std::max(actualMax, point.y());
    }
    QCOMPARE(actualMin, expectedMin); QCOMPARE(actualMax, expectedMax);
    QVERIFY2(reader.ReadDerivedGraph(expression, 4*1024*1024, computed, expressionStats, error, {10000,10100}), qPrintable(error));
    QCOMPARE(computed[1].samples.size(), 11);
    // Export traverses every sample even when the same window needs plot reduction.
    quint64 exported = 0;
    bool valuesMatch = true;
    const auto exportSample = [&](int id, double x, double value, quint32 segment, quint64 tick) {
        const int row = int(exported++);
        valuesMatch = valuesMatch && id == -2 && segment == 0 && tick == 1000 + quint64(row) * 10
            && x == row * 10 && value == (row % 200 - 100) - 2 * (row & 255);
        return true;
    };
    QVERIFY2(reader.ReadDerivedGraph(expression, 4*1024*1024, computed, expressionStats,
                                    error, {}, {}, exportSample, -2), qPrintable(error));
    QVERIFY(valuesMatch);
    QCOMPARE(exported, quint64(100000));
    QVERIFY(computed[1].samples.isEmpty());
    exported = 0;
    QVERIFY2(reader.ReadSignals({0}, 0, window, error, {10000,10100}, {},
        [&](int id, double x, double value, quint32 segment, quint64 tick) {
            const quint64 row = exported++;
            return id == 0 && segment == 0 && tick == 11000 + 10 * row
                && x == 10000 + 10 * row && value == double(row) - 100;
        }), qPrintable(error));
    QCOMPARE(exported, quint64(11));
    QVERIFY(window.series[0].samples.isEmpty());
    QVERIFY(!reader.ReadSignals({0}, 0, window, error, {}, {},
        [](int, double, double, quint32, quint64) { return false; }));
    QVERIFY2(reader.ReadAlignedSignals({0, 1}, 128 * 1024, aligned, error, {10000, 10100}, {}, 1), qPrintable(error));
    QCOMPARE(aligned.relation.samples.size(), 11);
    QVERIFY(!aligned.reduced);
    QVERIFY2(reader.ReadAlignedSignals({0, 1, 2}, 128 * 1024, aligned, error), qPrintable(error));
    QCOMPARE(aligned.series[0].samples.size(), aligned.series[2].samples.size());
}

void CoreTests::mixedReaderHonorsCacheBudget() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourcePath = dir.filePath(QStringLiteral("large.bin"));
    QFile source(sourcePath);
    QVERIFY(source.open(QIODevice::WriteOnly));
    const QByteArray sourceBytes = SyntheticVmcLog(100000, false);
    QCOMPARE(source.write(sourceBytes), qint64(sourceBytes.size()));
    source.close();

    pat::UnifiedLogWriteOptions options;
    options.targetChunkBytes = 64 * 1024;
    options.maxBufferedBytes = 128 * 1024;
    pat::UnifiedLogWriteResult writeResult;
    QString error;
    const QString binPath = dir.filePath(QStringLiteral("large.patbin"));
    const QString jsonPath = dir.filePath(QStringLiteral("large.json"));
    pat::UnifiedLogWriter writer;
    QVERIFY2(writer.ConvertVmcFiles({sourcePath}, binPath, jsonPath, options,
                                    writeResult, error), qPrintable(error));
    QVERIFY(writeResult.chunkCount > 1);
    QVERIFY(writeResult.peakBufferedBytes <= options.maxBufferedBytes + 26);

    pat::FormatDefinition format;
    QVERIFY2(pat::LoadFormatFromJson(jsonPath, format, error), qPrintable(error));
    pat::MixedDataSession session;
    session.SetCacheBudgetBytes(4 * 1024 * 1024);
    QVERIFY2(session.Open(binPath, format, error), qPrintable(error));
    QVERIFY2(session.LoadSignals({0, 1, 2}, error), qPrintable(error));
    QVERIFY(session.RetainedPointCount() < quint64(150000));
    QVERIFY(session.RetainedPointCount() > quint64(10000));
    QVERIFY(session.Series()[0].samples.contains(QPointF(0, -100)));
    QVERIFY(session.Series()[0].samples.constLast().x() <= 999990.0);
}

void CoreTests::displayTransformAndDifferenceSeries() {
    pat::FormatDefinition format;
    QString error;
    QVERIFY2(pat::LoadFormatFromJsonData(R"({
      "record_size":6,"signals":[
        {"name":"A","byte_offset":0,"value_type":"int16","unit":"m/s"},
        {"name":"B","byte_offset":2,"value_type":"int16","unit":"m/s"},
        {"name":"C","byte_offset":4,"value_type":"int16","unit":"°"}
      ]})", format, error), qPrintable(error));

    pat::SeriesProcessing processing;
    processing.Reset(format);
    processing.SetTransform(0, {0.5, 10.0});
    QCOMPARE(processing.Transform(0).Apply(4.0), 12.0);
    QVERIFY(!processing.Transform(0).IsIdentity());

    QVERIFY2(processing.AddDifference(0, 1, error), qPrintable(error));
    QVERIFY2(processing.AddSum(0, 1, error), qPrintable(error));
    QVERIFY(!processing.AddDifference(0, 2, error));
    QVERIFY(error.contains(QStringLiteral("单位不同")));

    QVector<pat::Series> source(3);
    source[0].samples = {{0, 10}, {1, 15}, {2, 18}};
    source[1].samples = {{0, 3}, {2, 8}};
    processing.RebuildDerived(source);
    QCOMPARE(processing.DerivedSeries().size(), 2);
    QCOMPARE(processing.DerivedSeries()[0].samples,
             (QVector<QPointF>{{0, 7}, {2, 10}}));
    QCOMPARE(processing.DerivedSeries()[1].samples,
             (QVector<QPointF>{{0, 13}, {2, 26}}));
    QVERIFY(processing.DerivedDefinitions()[1].title.contains(QStringLiteral("来源")));

    processing.ClearDerivedSamples();
    processing.AppendLive(7, {20, 6, 0}, 2);
    processing.AppendLive(8, {24, 5, 0}, 2);
    processing.AppendLive(9, {30, 8, 0}, 2);
    QCOMPARE(processing.DerivedSeries()[0].samples,
             (QVector<QPointF>{{8, 19}, {9, 22}}));
    QCOMPARE(processing.DerivedSeries()[1].samples,
             (QVector<QPointF>{{8, 29}, {9, 38}}));
    processing.ResetTransform(0);
    QVERIFY(processing.Transform(0).IsIdentity());

    processing.Reset(format);
    QVERIFY(processing.AddDerived(0, 1, pat::SeriesOperation::Difference, error, true));
    source[0].samples = {{0, 10}, {1, 15}, {2, 18}, {3, 30}, {4, 40}};
    source[1].samples = {{0.5, 3}, {2.5, 7}};
    processing.RebuildDerived(source);
    const auto interpolated = processing.DerivedSeries()[0].samples;
    QCOMPARE(interpolated.size(), 3);
    QVERIFY(std::isnan(interpolated[0].y()));
    QCOMPARE(interpolated[1], QPointF(1, 11));
    QCOMPARE(interpolated[2], QPointF(2, 12));
    source[1].samples = {{0.5, 3}, {1.5, qQNaN()}, {2.5, 7}};
    processing.RebuildDerived(source);
    for (const auto& point : processing.DerivedSeries()[0].samples) QVERIFY(std::isnan(point.y()));

    processing.Reset(format);
    QVERIFY(processing.AddDerived(0, 1, pat::SeriesOperation::Difference, error, false, true));
    QVERIFY(processing.AddDerived(0, 1, pat::SeriesOperation::Sum, error, false, true));
    source[0].samples = {{0,1}, {.001,2}, {.002,3}, {.003,4}, {.004,5}};
    source[1].samples = {{0,10}, {.002,20}, {.004,30}};
    const auto original = source[0].samples;
    processing.RebuildDerived(source);
    QCOMPARE(processing.DerivedSeries()[0].samples,
        (QVector<QPointF>{{0,-9},{.001,-9},{.001,-8},{.002,-8},{.002,-17},{.003,-17},{.003,-16},{.004,-16},{.004,-25}}));
    QCOMPARE(processing.DerivedSeries()[1].samples.last(), QPointF(.004,35));
    QCOMPARE(source[0].samples, original);

    // Affine operands and chained temporary signals use event samples, not step corners.
    QVERIFY(processing.AddDerived(-1, 0, pat::SeriesOperation::Sum, error, false, true, {2, 10}));
    processing.RebuildDerived(source);
    QCOMPARE(processing.DerivedSeries()[2].samples.last(), QPointF(.004, -35));
    QCOMPARE(processing.DerivedSeries()[2].samples[2], QPointF(.001, -4));
    processing.RemoveDerivedSignal(-1);
    QVERIFY(!processing.DerivedDefinitions()[0].visible);
    QCOMPARE(processing.DerivedDefinitions()[2].leftSignal, -1);
    processing.RebuildDerived(source);
    QCOMPARE(processing.DerivedSeries()[2].samples.last(), QPointF(.004, -35));
    QVERIFY(!processing.AddDifference(-99, 0, error));
    QVERIFY(!processing.AddDerived(0, 1, pat::SeriesOperation::Sum, error, false, false, {qInf(), 0}));
    processing.ClearDerivedSamples();
    processing.AppendLive(1, {5, 30, 0});
    QCOMPARE(processing.DerivedSeries()[2].samples.last(), QPointF(1, -35));
    processing.ClearDerivedSignals();
    QVERIFY(processing.DerivedDefinitions().isEmpty());

    // B has fewer events in the overlap, but it remains the denominator.
    source[0].samples = {{0,5},{1,6},{2,8},{3,10},{4,11},{5,12}};
    source[1].samples = {{0.5,2},{2.5,0},{4.5,4}};
    QVERIFY2(processing.AddDerived(0, 1, pat::SeriesOperation::Divide, error,
                                  false, false, {}, {}, true), qPrintable(error));
    QVERIFY(processing.AddDerived(0, 2, pat::SeriesOperation::Multiply, error,
                                 false, false, {}, {}, true));
    QVERIFY(processing.DerivedDefinitions()[0].unit.isEmpty());
    QCOMPARE(processing.DerivedDefinitions()[1].unit, QStringLiteral("m/s·°"));
    processing.RebuildDerived(source);
    const auto& quotient = processing.DerivedSeries()[0].samples;
    QCOMPARE(quotient.size(), 3);
    QCOMPARE(quotient[0], QPointF(.5, 2.5));
    QCOMPARE(quotient[1].x(), 2.5);
    QVERIFY(std::isnan(quotient[1].y()));
    QCOMPARE(quotient[2], QPointF(4.5, 2.75));
    processing.ClearDerivedSamples();
    processing.AppendLive(0, {6, 2, 5});
    processing.AppendLive(1, {6, 0, 5});
    QCOMPARE(processing.DerivedSeries()[0].samples.first(), QPointF(0,3));
    QVERIFY(std::isnan(processing.DerivedSeries()[0].samples.last().y()));
    QCOMPARE(processing.DerivedSeries()[1].samples.first(), QPointF(0,30));
}

void CoreTests::trajectoryPairsByRecordOrSampleIndex() {
    pat::Series longitude, latitude, altitude;
    longitude.samples = {{0, 116.0}, {1, 116.1}, {2, 116.2}};
    latitude.samples = {{0, 39.0}, {2, 39.2}};

    const auto live = pat::PairTrajectorySamples(longitude, latitude,
                                                pat::TrajectoryPairing::SampleIndex);
    QCOMPARE(live, (QVector<QPointF>{{116.0, 39.0}, {116.2, 39.2}}));

    latitude.samples = {{0, 39.0}, {0.5, 39.1}, {1.0, 39.2}};
    const auto offline = pat::PairTrajectorySamples(longitude, latitude,
                                                   pat::TrajectoryPairing::RecordOrder);
    QCOMPARE(offline, (QVector<QPointF>{{116.0, 39.0}, {116.1, 39.1}, {116.2, 39.2}}));

    QVector<QPointF> path;
    for (int i = 0; i < 100; ++i) path.append({double(i), i == 50 ? 1000.0 : 0.0});
    const auto reduced = pat::DecimateTrajectory(path, 18);
    QVERIFY(reduced.size() <= 18);
    QCOMPARE(reduced.first(), path.first());
    QCOMPARE(reduced.last(), path.last());
    QVERIFY(reduced.contains(path[50]));

    longitude.samples = {{0, 116.0}, {1, 116.1}, {2, 116.2}, {3, 116.3}};
    latitude.samples = {{0, 39.0}, {2, 39.2}, {3, 39.3}};
    altitude.samples = {{0, 100.0}, {1, 101.0}, {2, 102.0}, {3, 200.0}};
    const auto spatial = pat::PairTrajectorySamples3D(
        longitude, latitude, altitude, pat::TrajectoryPairing::SampleIndex);
    QCOMPARE(spatial.size(), 3);
    QCOMPARE(spatial[1].sampleKey, 2.0);
    QCOMPARE(spatial[1].z, 102.0);
    QVector<pat::TrajectoryPoint3D> spatialPath;
    for (int i = 0; i < 100; ++i) {
        spatialPath.append({double(i), double(i), double(i % 5), i == 55 ? 999.0 : 0.0});
    }
    const auto reduced3D = pat::DecimateTrajectory3D(spatialPath, 26);
    QVERIFY(reduced3D.size() <= 26);
    QCOMPARE(reduced3D.first().sampleKey, 0.0);
    QCOMPARE(reduced3D.last().sampleKey, 99.0);
    QVERIFY(std::any_of(reduced3D.begin(), reduced3D.end(),
                        [](const auto& point) { return point.z == 999.0; }));
}

void CoreTests::jsonGuideExampleDecodes() {
    QFile guide(QString::fromUtf8(PAT_SOURCE_DIR)
                + QStringLiteral("/docs/协议模板JSON编辑指南.md"));
    QVERIFY(guide.open(QIODevice::ReadOnly));
    QByteArray content = guide.readAll();
    content.replace("\r\n", "\n");
    const qsizetype start = content.indexOf("```json\n");
    QVERIFY(start >= 0);
    const qsizetype jsonStart = start + qsizetype(sizeof("```json\n") - 1);
    const qsizetype end = content.indexOf("\n```", jsonStart);
    QVERIFY(end > jsonStart);

    pat::FormatDefinition format;
    QString error;
    QVERIFY2(pat::LoadFormatFromJsonData(content.mid(jsonStart, end - jsonStart), format, error),
             qPrintable(error));
    pat::SerialFrameAssembler assembler({format});
    const QByteArray frame = QByteArray::fromHex("aa5590010596");
    const auto frames = assembler.Feed(frame);
    QCOMPARE(frames.size(), 1);
    pat::RecordDecoder decoder(format);
    QVector<double> values;
    QVERIFY2(decoder.Decode(frames.first().bytes, values, error), qPrintable(error));
    QCOMPARE(values.size(), 3);
    QCOMPARE(values[0], 0.0);
    QCOMPARE(values[1], 5.0);
    QCOMPARE(values[2], 1.0);
}

void CoreTests::legacyAndEndian() {
    pat::FormatDefinition format;
    QString error;
    QVERIFY2(pat::LoadFormatFromJsonData(R"({"record_size":4,"endianness":"big",
        "signals":[{"name":"signed","byte_offset":0,"value_type":"int16"},
                   {"name":"small","byte_offset":2,"value_type":"uint8"}]})",
        format, error), qPrintable(error));
    QVERIFY(!format.HasFraming());
    pat::RecordDecoder decoder(format);
    QVector<double> values;
    QVERIFY2(decoder.Decode(QByteArray::fromHex("ff9cfe00"), values, error), qPrintable(error));
    QCOMPARE(values.size(), 2);
    QCOMPARE(values[0], -100.0);
    QCOMPARE(values[1], 254.0);
}

void CoreTests::legacyFileRegression() {
    pat::FormatDefinition format;
    QString error;
    QVERIFY2(pat::LoadFormatFromJsonData(R"({
      "record_size":8,"endianness":"little","time_unit":"s",
      "signals":[{"name":"sine","byte_offset":0,"value_type":"float32","time_scale":0.02},
                 {"name":"cosine","byte_offset":4,"value_type":"float32","time_scale":0.02}]
    })", format, error), qPrintable(error));
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("legacy.bin"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray record = QByteArray::fromHex("0000803f000000bf");
    QCOMPARE(file.write(record + record), qint64(16));
    file.close();
    pat::RecordParser parser(format);
    QVector<pat::Series> series;
    QVERIFY2(parser.ParseFile(path, series, error), qPrintable(error));
    QCOMPARE(series.size(), 2);
    QCOMPARE(series[0].samples.size(), 2);
    QCOMPARE(series[0].samples[0], QPointF(0.0, 1.0));
    QCOMPARE(series[1].samples[0], QPointF(0.0, -0.5));
    QCOMPARE(series[0].samples[1].x(), 0.02);
}

void CoreTests::framedAcrossChunks() {
    pat::FormatDefinition format;
    QString error;
    QVERIFY2(pat::LoadFormatFromJsonData(kFramedFormat, format, error), qPrintable(error));
    pat::SerialFrameAssembler assembler({format});
    QVERIFY(assembler.ConfigurationError().isEmpty());
    QVERIFY(assembler.Feed(QByteArray::fromHex("99aa")).isEmpty());
    const auto frames = assembler.Feed(QByteArray::fromHex("559001aa559101"));
    QCOMPARE(frames.size(), 2);
    QCOMPARE(frames[0].bytes.toHex(), QByteArray("aa559001"));
    QCOMPARE(frames[1].bytes.toHex(), QByteArray("aa559101"));
    QCOMPARE(assembler.SkippedBytes(), quint64(1));
    QCOMPARE(assembler.PendingBytes(), qsizetype(0));

    pat::RecordDecoder decoder(format);
    QVector<double> values;
    QVERIFY2(decoder.Decode(frames[0].bytes, values, error), qPrintable(error));
    QCOMPARE(values[0], 0.0);
    QVERIFY2(decoder.Decode(frames[1].bytes, values, error), qPrintable(error));
    QVERIFY(qAbs(values[0] - 0.1) < 1e-9);
}

void CoreTests::replayUsesSameDecoder() {
    pat::FormatDefinition format;
    QString error;
    QVERIFY2(pat::LoadFormatFromJsonData(kFramedFormat, format, error), qPrintable(error));
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("raw.bin"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(QByteArray::fromHex("00aa559001aa559101aa")), qint64(10));
    file.close();
    pat::RecordParser parser(format);
    QVector<pat::Series> series;
    QVERIFY2(parser.ParseFile(path, series, error), qPrintable(error));
    QCOMPARE(series.size(), 1);
    QCOMPARE(series[0].samples.size(), 2);
    QCOMPARE(series[0].samples[0], QPointF(0.0, 0.0));
    QCOMPARE(series[0].samples[1].x(), 1.0);
    QVERIFY(qAbs(series[0].samples[1].y() - 0.1) < 1e-9);
}

void CoreTests::invalidFraming() {
    pat::FormatDefinition format;
    QString error;
    const QByteArray invalid = QByteArray(kFramedFormat).replace("\"frame_length\": 4",
                                                              "\"frame_length\": 5");
    QVERIFY(!pat::LoadFormatFromJsonData(invalid, format, error));
    QVERIFY(error.contains(QStringLiteral("frame_length")));
}

void CoreTests::invalidBitSelection() {
    pat::FormatDefinition format;
    QString error;
    QVERIFY(!pat::LoadFormatFromJsonData(R"({"record_size":1,"signals":[
      {"name":"bad","byte_offset":0,"value_type":"uint8","bit_offset":7,"bit_width":2}]})",
      format, error));
    QVERIFY(error.contains(QStringLiteral("位段")));
    QVERIFY(!pat::LoadFormatFromJsonData(R"({"record_size":1,"signals":[
      {"name":"bad","byte_offset":0,"value_type":"int8","bit_offset":0,"bit_width":1}]})",
      format, error));
    QVERIFY(error.contains(QStringLiteral("位段")));
    QVERIFY2(pat::LoadFormatFromJsonData(R"({"record_size":2,"endianness":"big","signals":[
      {"name":"slice","byte_offset":0,"value_type":"uint16","bit_offset":4,"bit_width":4}]})",
      format, error), qPrintable(error));
    pat::RecordDecoder decoder(format);
    QVector<double> values;
    QVERIFY2(decoder.Decode(QByteArray::fromHex("1234"), values, error), qPrintable(error));
    QCOMPARE(values[0], 3.0);
}

void CoreTests::cp01B3NavigationChecksum() {
    pat::FormatDefinition format;
    QString error;
    const QString templatePath = QString::fromUtf8(PAT_SOURCE_DIR)
                                 + QStringLiteral("/samples/cp01_b3_navigation.json");
    QVERIFY2(pat::LoadFormatFromJson(templatePath, format, error), qPrintable(error));
    QCOMPARE(format.recordSize, 86);
    QCOMPARE(format.signalFormats.size(), size_t(82));
    QCOMPARE(format.frameHeader.toHex(), QByteArray("eb901a56"));
    QVERIFY(format.HasSum8Checksum());
    QFile templateFile(templatePath);
    QVERIFY(templateFile.open(QIODevice::ReadOnly));
    const QByteArray originalTemplate = templateFile.readAll();
    QByteArray invalidTemplate = originalTemplate;
    QVERIFY(invalidTemplate.replace("\"byte_offset\": 85", "\"byte_offset\": 84")
                != originalTemplate);
    pat::FormatDefinition rejected;
    QVERIFY(!pat::LoadFormatFromJsonData(invalidTemplate, rejected, error));
    QVERIFY(error.contains(QStringLiteral("checksum")));

    QByteArray frame(86, '\0');
    frame.replace(0, 4, QByteArray::fromHex("eb901a56"));
    auto put16 = [&](int offset, quint16 value) {
        frame[offset] = static_cast<char>(value & 0xff);
        frame[offset + 1] = static_cast<char>(value >> 8);
    };
    auto put32 = [&](int offset, quint32 value) {
        for (int i = 0; i < 4; ++i) frame[offset + i] = static_cast<char>((value >> (8 * i)) & 0xff);
    };
    put16(4, 2300);                          // GPS week
    put32(6, 123456789);                     // Raw GPS week seconds
    frame[10] = static_cast<char>(0x4B);     // System status 1: bits 0, 1, 3, 6
    frame[11] = static_cast<char>(0x45);     // System status 2: navigation 5, positioning 4
    put32(16, 0x00004001);                  // Alarm bits 0 and 14
    put32(20, 0x00000004);                  // Fault bit 2
    put16(24, static_cast<quint16>(-1234));  // Roll = -12.34 degrees
    put16(26, 250);                          // Pitch = 2.50 degrees
    put16(28, 9000);                         // Yaw = 90.00 degrees
    put32(30, 1163971287);                  // GNSS longitude = 116.3971287 degrees
    put32(34, 399165278);                   // GNSS latitude = 39.9165278 degrees
    put32(74, 12345);                       // Combined altitude = 123.45 m
    frame[84] = 7;
    quint8 sum = 0;
    for (int i = 2; i <= 84; ++i) sum = static_cast<quint8>(sum + static_cast<quint8>(frame[i]));
    frame[85] = static_cast<char>(sum);
    QFile sample(QString::fromUtf8(PAT_SOURCE_DIR)
                 + QStringLiteral("/samples/cp01_b3_synthetic.hex"));
    QVERIFY(sample.open(QIODevice::ReadOnly));
    QCOMPARE(QByteArray::fromHex(sample.readAll().trimmed()), frame);

    pat::RecordDecoder decoder(format);
    QVector<double> values;
    QVERIFY2(decoder.Decode(frame, values, error), qPrintable(error));
    QCOMPARE(values[0], -12.34);
    QCOMPARE(values[1], 2.5);
    QCOMPARE(values[2], 90.0);
    QCOMPARE(values[3], 123.45);
    const auto valueFor = [&](const QString& name) {
        for (size_t i = 0; i < format.signalFormats.size(); ++i) {
            if (format.signalFormats[i].name == name) return values[static_cast<qsizetype>(i)];
        }
        return qQNaN();
    };
    QCOMPARE(valueFor(QStringLiteral("GPS周")), 2300.0);
    QCOMPARE(valueFor(QStringLiteral("GPS周秒")), 123456789.0);
    QCOMPARE(valueFor(QStringLiteral("系统状态1_导航运行")), 1.0);
    QCOMPARE(valueFor(QStringLiteral("系统状态1_GNSS航迹角有效")), 0.0);
    QCOMPARE(valueFor(QStringLiteral("系统状态2_导航状态码")), 5.0);
    QCOMPARE(valueFor(QStringLiteral("系统状态2_定位状态码")), 4.0);
    QCOMPARE(valueFor(QStringLiteral("告警字_滚转角")), 1.0);
    QCOMPARE(valueFor(QStringLiteral("告警字_北向速度")), 1.0);
    QCOMPARE(valueFor(QStringLiteral("故障字_偏航角")), 1.0);
    QCOMPARE(valueFor(QStringLiteral("故障字_滚转角")), 0.0);
    QVERIFY(qAbs(valueFor(QStringLiteral("GNSS经度")) - 116.3971287) < 1e-9);
    QVERIFY(qAbs(valueFor(QStringLiteral("GNSS纬度")) - 39.9165278) < 1e-9);
    QCOMPARE(valueFor(QStringLiteral("校验")), static_cast<double>(sum));

    QByteArray corrupt = frame;
    corrupt[24] = static_cast<char>(corrupt[24] ^ 1);
    pat::SerialFrameAssembler assembler({format});
    QVERIFY(assembler.ConfigurationError().isEmpty());
    QVERIFY(assembler.Feed(frame.left(30)).isEmpty());
    const auto first = assembler.Feed(frame.mid(30) + corrupt + frame);
    QCOMPARE(first.size(), 2);
    QCOMPARE(first[0].bytes, frame);
    QCOMPARE(first[1].bytes, frame);
    QCOMPARE(assembler.SkippedBytes(), quint64(86));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    pat::CaptureSession capture(format);
    QVERIFY2(capture.Start(dir.path(), error), qPrintable(error));
    QVector<pat::LiveSample> liveSamples;
    QVERIFY2(capture.Feed(frame + corrupt + frame, liveSamples, error), qPrintable(error));
    QCOMPARE(liveSamples.size(), 2);
    QCOMPARE(liveSamples[0].values[0], -12.34);
    QCOMPARE(liveSamples[1].index, quint64(1));
    QCOMPARE(capture.SkippedBytes(), quint64(86));
    QVERIFY2(capture.Stop(error), qPrintable(error));
    QFile capturedRaw(capture.RawPath());
    QVERIFY(capturedRaw.open(QIODevice::ReadOnly));
    QCOMPARE(capturedRaw.readAll(), frame + corrupt + frame);
    QFile capturedCsv(capture.CsvPath());
    QVERIFY(capturedCsv.open(QIODevice::ReadOnly));
    QCOMPARE(capturedCsv.readAll().count('\n'), qsizetype(3));

    const QString rawPath = dir.filePath(QStringLiteral("cp01.bin"));
    QFile raw(rawPath);
    QVERIFY(raw.open(QIODevice::WriteOnly));
    QCOMPARE(raw.write(frame + corrupt + frame), qint64(258));
    raw.close();
    pat::RecordParser parser(format);
    QVector<pat::Series> series;
    QVERIFY2(parser.ParseFile(rawPath, series, error), qPrintable(error));
    QCOMPARE(series.size(), 82);
    QCOMPARE(series[0].samples.size(), 2);
    QCOMPARE(series[0].samples[0].y(), -12.34);
    QCOMPARE(series[0].samples[1].x(), 1.0);
}

void CoreTests::hexTextAndExport() {
    pat::FormatDefinition format;
    QString error;
    QVERIFY2(pat::LoadFormatFromJsonData(kFramedFormat, format, error), qPrintable(error));
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inputPath = dir.filePath(QStringLiteral("mixed.txt"));
    QFile input(inputPath);
    QVERIFY(input.open(QIODevice::WriteOnly));
    const QByteArray text = "\xe6\x8e\xa5\xe6\x94\xb6: AA 55 90 01 \xe6\x97\xa0\xe6\x95\x88\n"
                            "0xAA, 0x55, 0x91, 0x01\n";
    QCOMPARE(input.write(text), qint64(text.size()));
    input.close();

    pat::RecordParser parser(format);
    QVector<pat::Series> series;
    QVERIFY2(parser.ParseFile(inputPath, series, error), qPrintable(error));
    QCOMPARE(series[0].samples.size(), 2);

    pat::FrameExportOptions options;
    options.category = pat::FrameCategory::ByteIndex;
    options.byteIndex = 2;
    pat::FrameExportResult result;
    const QString outputPath = dir.filePath(QStringLiteral("frames.txt"));
    QVERIFY2(pat::ExportFrames(inputPath, outputPath, format, options, result, error), qPrintable(error));
    QCOMPARE(result.frameCount, quint64(2));
    QCOMPARE(result.skippedTextTokens, quint64(2));
    QFile output(outputPath);
    QVERIFY(output.open(QIODevice::ReadOnly));
    const QByteArray exported = output.readAll();
    QVERIFY(exported.startsWith("\xe5\x88\x86\xe7\xb1\xbb\t\xe5\xb8\xa7\xe6\x95\xb0\xe6\x8d\xae\n"));
    QVERIFY(exported.contains("90\tAA 55 90 01\n"));
    QVERIFY(exported.contains("91\tAA 55 91 01\n"));

    options.format = pat::FrameExportFormat::Csv;
    options.category = pat::FrameCategory::SignalValue;
    options.signalIndex = 0;
    const QString csvPath = dir.filePath(QStringLiteral("frames.csv"));
    QVERIFY2(pat::ExportFrames(inputPath, csvPath, format, options, result, error), qPrintable(error));
    QFile csv(csvPath);
    QVERIFY(csv.open(QIODevice::ReadOnly));
    const QList<QByteArray> csvLines = csv.readAll().trimmed().split('\n');
    QCOMPARE(csvLines.size(), 3);
    QVERIFY(csvLines[0].startsWith("\xe5\x88\x86\xe7\xb1\xbb,"));
    QVERIFY(qAbs(csvLines[1].split(',').first().toDouble()) < 1e-9);
    QVERIFY(qAbs(csvLines[2].split(',').first().toDouble() - 0.1) < 1e-9);
}

void CoreTests::longContinuousHexText() {
    QByteArray text(1200000, 'A');
    QBuffer input(&text);
    QVERIFY(input.open(QIODevice::ReadOnly));
    pat::InputReadStats stats;
    QString error;
    quint64 consumed = 0;
    const auto consume = [&](const QByteArray& bytes) {
        consumed += static_cast<quint64>(bytes.size());
        return bytes.count(char(0xAA)) == bytes.size();
    };
    QVERIFY2(pat::ReadInputBytes(input, true, consume, stats, error), qPrintable(error));
    QCOMPARE(consumed, quint64(600000));
    QCOMPARE(stats.validBytes, consumed);
}

void CoreTests::liveBufferBounded() {
    pat::FormatDefinition format;
    QString error;
    QVERIFY2(pat::LoadFormatFromJsonData(kFramedFormat, format, error), qPrintable(error));
    pat::LiveDataSession session;
    session.Reset(format, 2);
    QVERIFY(session.Append(0, {1.0}));
    QVERIFY(session.Append(1, {2.0}));
    QVERIFY(session.Append(2, {3.0}));
    session.UpdateStatistics();
    QCOMPARE(session.SeriesData()[0].samples.size(), 2);
    QCOMPARE(session.SeriesData()[0].samples[0], QPointF(1.0, 2.0));
    QCOMPARE(session.Statistics().maxX, 2.0);
    QCOMPARE(session.Statistics().minY, 2.0);
    QCOMPARE(session.Statistics().maxY, 3.0);
}

void CoreTests::captureLogsAreIndependentOfDisplay() {
    pat::FormatDefinition format;
    QString error;
    QVERIFY2(pat::LoadFormatFromJsonData(kFramedFormat, format, error), qPrintable(error));
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    pat::CaptureSession capture(format);
    QVERIFY2(capture.Start(dir.path(), error), qPrintable(error));
    QVector<pat::LiveSample> samples;
    QVERIFY2(capture.Feed(QByteArray::fromHex("ffaa"), samples, error), qPrintable(error));
    QVERIFY(samples.isEmpty());
    QVERIFY2(capture.Feed(QByteArray::fromHex("559001aa559101"), samples, error), qPrintable(error));
    QCOMPARE(samples.size(), 2);
    QCOMPARE(samples[0].index, quint64(0));
    QCOMPARE(samples[1].index, quint64(1));
    QCOMPARE(capture.FrameCount(), quint64(2));
    QCOMPARE(capture.SkippedBytes(), quint64(1));
    QVERIFY2(capture.Stop(error), qPrintable(error));
    QFile raw(capture.RawPath());
    QVERIFY(raw.open(QIODevice::ReadOnly));
    QCOMPARE(raw.readAll(), QByteArray::fromHex("ffaa559001aa559101"));
    QFile csv(capture.CsvPath());
    QVERIFY(csv.open(QIODevice::ReadOnly));
    const QList<QByteArray> lines = csv.readAll().trimmed().split('\n');
    QCOMPARE(lines.size(), 3);
    QCOMPARE(lines[0], QByteArray("timestamp,temperature"));
    QVERIFY(lines[1].split(',').first().endsWith('Z'));
    QVERIFY(qAbs(lines[1].split(',').last().toDouble() - 0.0) < 1e-9);
    QVERIFY(qAbs(lines[2].split(',').last().toDouble() - 0.1) < 1e-9);
}

void CoreTests::oneHourSimulatedStream() {
    constexpr auto formatJson = R"({
      "schema_version":2,"template_id":"load_test","record_size":100,
      "endianness":"little",
      "framing":{"kind":"fixed_header","header_hex":"AA55","frame_length":100},
      "signals":[{"name":"counter","byte_offset":2,"value_type":"uint16"}]
    })";
    pat::FormatDefinition format;
    QString error;
    QVERIFY2(pat::LoadFormatFromJsonData(formatJson, format, error), qPrintable(error));
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    pat::CaptureSession capture(format);
    QVERIFY2(capture.Start(dir.path(), error), qPrintable(error));
    QCryptographicHash expectedHash(QCryptographicHash::Sha256);
    QVector<pat::LiveSample> samples;
    for (int second = 0; second < 3600; ++second) {
        QByteArray block;
        block.reserve(50 * 100);
        for (int frameNumber = 0; frameNumber < 50; ++frameNumber) {
            const int index = second * 50 + frameNumber;
            QByteArray frame(100, '\0');
            frame[0] = static_cast<char>(0xAA);
            frame[1] = static_cast<char>(0x55);
            frame[2] = static_cast<char>(index & 0xFF);
            frame[3] = static_cast<char>((index >> 8) & 0xFF);
            block.append(frame);
        }
        expectedHash.addData(block);
        QVERIFY2(capture.Feed(block, samples, error), qPrintable(error));
        QCOMPARE(samples.size(), 50);
        QCOMPARE(samples.last().index, quint64(second * 50 + 49));
    }
    QVERIFY2(capture.Stop(error), qPrintable(error));
    QCOMPARE(capture.FrameCount(), quint64(180000));
    QCOMPARE(capture.SkippedBytes(), quint64(0));
    QFile raw(capture.RawPath());
    QVERIFY(raw.open(QIODevice::ReadOnly));
    QCOMPARE(raw.size(), qint64(18000000));
    QCOMPARE(QCryptographicHash::hash(raw.readAll(), QCryptographicHash::Sha256), expectedHash.result());
    QFile csv(capture.CsvPath());
    QVERIFY(csv.open(QIODevice::ReadOnly));
    QCOMPARE(csv.readAll().count('\n'), qsizetype(180001));
}

QTEST_GUILESS_MAIN(CoreTests)
#include "CoreTests.moc"
