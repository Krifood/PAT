#include "core/PlotCsvExporter.h"
#include "core/FormatDefinition.h"

#include <QTemporaryFile>
#include <QTextStream>
#include <algorithm>
#include <cmath>
#include <queue>
#include <vector>

namespace pat {
namespace {

constexpr qsizetype kBlockSamples = 1024;

struct Sample {
    quint64 tick;
    double time;
    double value;
    quint32 segment;
};

struct Block {
    qint64 offset;
    qsizetype count;
};

struct Column {
    QVector<Block> blocks;
    QVector<Sample> buffer;
    qsizetype readBlock = 0;
    qsizetype position = 0;
};

void WriteHeading(QTextStream& csv, QString heading) {
    heading.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    csv << '"' << heading << '"';
}

}  // namespace

bool WritePlotCsv(QIODevice& output, const QStringList& names, const QString& timeUnit,
                  bool compareRawTimestamps, const PlotSampleProducer& produce,
                  quint64& rows, QString& error, const std::function<bool()>& cancelled,
                  const QStringList& groupKeys, const QStringList& groupNames) {
    rows = 0;
    QTemporaryFile spool;
    if (!spool.open()) {
        error = spool.errorString();
        return false;
    }
    // One file holds blocks from every column. Memory depends on the column count,
    // rather than the number of samples in the selected interval.
    QVector<Column> columns(names.size());
    const auto flushBlock = [&](Column& column) {
        if (column.buffer.isEmpty()) return true;
        const qint64 bytes = column.buffer.size() * sizeof(Sample);
        column.blocks.append({spool.pos(), column.buffer.size()});
        if (spool.write(reinterpret_cast<const char*>(column.buffer.constData()), bytes) != bytes) {
            error = spool.errorString();
            return false;
        }
        column.buffer.clear();
        return true;
    };
    QString producerError;
    const bool produced = produce([&](int index, double time, double value, quint32 segment, quint64 tick) {
        if (cancelled && cancelled()) return false;
        if (index < 0 || index >= columns.size() || !std::isfinite(time)) {
            error = QStringLiteral("导出采样的列号或时间非法");
            return false;
        }
        auto& column = columns[index];
        column.buffer.append({tick, time, value, segment});
        return column.buffer.size() < kBlockSamples || flushBlock(column);
    }, producerError);
    if (!produced || !error.isEmpty()) {
        if (error.isEmpty()) error = producerError;
        return false;
    }
    for (auto& column : columns) if (!flushBlock(column)) return false;
    if (!spool.flush()) {
        error = spool.errorString();
        return false;
    }

    const auto compare = [&](const Sample& a, const Sample& b) {
        if (compareRawTimestamps) {
            if (a.segment != b.segment) return a.segment < b.segment ? -1 : 1;
            if (a.tick != b.tick) return a.tick < b.tick ? -1 : 1;
            return 0;
        }
        if (a.time == b.time) return 0;
        return a.time < b.time ? -1 : 1;
    };
    const auto current = [&](int index) -> const Sample& {
        const auto& column = columns.at(index);
        return column.buffer.at(column.position);
    };
    const auto later = [&](int a, int b) { return compare(current(a), current(b)) > 0; };
    using Queue = std::priority_queue<int, std::vector<int>, decltype(later)>;
    struct Group {
        QString name;
        QVector<int> indices;
        Queue pending;
    };
    std::vector<Group> groups;
    QHash<QString, size_t> groupByKey;
    for (int index = 0; index < columns.size(); ++index) {
        const auto key = groupKeys.value(index);
        if (!groupByKey.contains(key)) {
            groupByKey.insert(key, groups.size());
            groups.push_back({groupNames.value(index), {}, Queue(later)});
        }
        groups[groupByKey.value(key)].indices.append(index);
    }
    const auto loadBlock = [&](int index, Queue& pending) {
        auto& column = columns[index];
        if (column.readBlock == column.blocks.size()) return true;
        const auto block = column.blocks.at(column.readBlock++);
        column.buffer.resize(block.count);
        column.position = 0;
        const qint64 bytes = block.count * sizeof(Sample);
        if (!spool.seek(block.offset) || spool.read(reinterpret_cast<char*>(column.buffer.data()), bytes) != bytes) {
            error = QStringLiteral("导出采样临时文件读取失败");
            return false;
        }
        pending.push(index);
        return true;
    };
    for (auto& group : groups)
        for (int index : group.indices) if (!loadBlock(index, group.pending)) return false;

    QString normalized;
    double secondsFactor = 1.0;
    const bool physicalTime = NormalizeTimeUnit(timeUnit, normalized, secondsFactor);
    QTextStream csv(&output);
    csv.setRealNumberPrecision(std::numeric_limits<double>::max_digits10);
    const QString timeHeading = QStringLiteral("time_") + (physicalTime ? QStringLiteral("s") : timeUnit);
    for (size_t i = 0; i < groups.size(); ++i) {
        if (i) csv << ',';
        const auto& group = groups[i];
        for (int index : group.indices) {
            WriteHeading(csv, names.at(index));
            csv << ',';
        }
        const QString prefix = group.name.isEmpty() ? QString::number(i + 1) : group.name;
        WriteHeading(csv, groups.size() == 1 ? timeHeading : prefix + QStringLiteral(" - ") + timeHeading);
    }
    csv << "\r\n";

    QVector<int> atTime;
    QVector<bool> present(names.size(), false);
    while (std::any_of(groups.cbegin(), groups.cend(), [](const Group& group) {
        return !group.pending.empty();
    })) {
        if (cancelled && cancelled()) return false;
        for (size_t i = 0; i < groups.size(); ++i) {
            if (i) csv << ',';
            auto& group = groups[i];
            auto& pending = group.pending;
            if (pending.empty()) {
                for (int index : group.indices) {
                    Q_UNUSED(index)
                    csv << ',';
                }
                continue;
            }
            const Sample key = current(pending.top());
            // Advance after writing so duplicate timestamps stay on separate rows.
            while (!pending.empty() && compare(current(pending.top()), key) == 0) {
                const int index = pending.top();
                pending.pop();
                atTime.append(index);
                present[index] = true;
            }
            for (int index : group.indices) {
                if (present[index]) {
                    const double value = current(index).value;
                    if (std::isnan(value)) csv << "NaN";
                    else csv << value;
                }
                csv << ',';
            }
            csv << key.time * secondsFactor;
            for (int index : atTime) {
                present[index] = false;
                auto& column = columns[index];
                if (++column.position < column.buffer.size()) pending.push(index);
                else if (!loadBlock(index, pending)) return false;
            }
            atTime.clear();
        }
        csv << "\r\n";
        ++rows;
        if (csv.status() != QTextStream::Ok) break;
    }
    csv.flush();
    if (csv.status() != QTextStream::Ok) {
        error = QStringLiteral("写入 CSV 失败：%1").arg(output.errorString());
        return false;
    }
    return true;
}

}  // namespace pat
