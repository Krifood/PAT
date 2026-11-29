#include "core/IndexedMixedReader.h"
#include "core/MixedChunkIO.h"
#include "core/RecordDecoder.h"

#include <QFile>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>

namespace pat {
namespace {
struct Event {
    quint32 segment = 0;
    quint64 tick = 0;
    double x = 0, y = qQNaN();
};
using Next = std::function<bool(Event&)>;
struct SourceCursor {
    QVector<const MixedChunkIndex*> chunks;
    qsizetype chunk = 0;
    quint32 record = 0;
    QByteArray bytes;
    std::unique_ptr<RecordDecoder> decoder;
    QVector<double> values;
    double scale = 1;
    Event previous;
    bool hadPrevious = false;
};
struct PairCursor {
    Next left, right;
    Event a, b, previousA, previousB;
    bool started = false, hasA = false, hasB = false;
    bool hadA = false, hadB = false;
};
}

bool IndexedMixedReader::ReadDerivedGraph(const QVector<MixedAlignment>& graph, qsizetype budget,
    QVector<Series>& relations, MixedReadResult& statistics, QString& error,
    const MixedReadWindow& window, const std::function<bool()>& cancelled,
    const SampleSink& sink, int targetSignal) const {
    error.clear();
    if (!IsOpen() || graph.isEmpty() || graph.size() > 128 || budget < 65536
        || (sink && (targetSignal >= 0 || targetSignal < -graph.size()))
        || !std::isfinite(window.minX) || std::isnan(window.maxX) || window.minX < 0 || window.minX > window.maxX) {
        error = QStringLiteral("临时信号计算参数非法或缓存不足"); return false;
    }
    for (int i = 0; i < graph.size(); ++i) {
        const auto& node = graph[i];
        if (node.indices.size() != 2 || node.operation < 0 || node.operation > int(SeriesOperation::Divide)
            || int(node.interpolate) + int(node.holdPrevious) + int(node.sparseTimeline) > 1
            || !std::isfinite(node.leftTransform.scale) || !std::isfinite(node.leftTransform.offset)
            || !std::isfinite(node.rightTransform.scale) || !std::isfinite(node.rightTransform.offset)) {
            error = QStringLiteral("临时信号表达式非法"); return false;
        }
        for (int id : node.indices) {
            if (id >= int(format_.signalFormats.size()) || (id < 0 && id < -i)) {
                error = QStringLiteral("临时信号依赖不存在或形成循环"); return false;
            }
        }
    }
    QFile file(path_);
    if (!file.open(QIODevice::ReadOnly)) { error = file.errorString(); return false; }
    const auto compare = [&](const Event& a, const Event& b, bool tolerant = false) {
        if (a.segment != b.segment) return a.segment < b.segment ? -1 : 1;
        if (!fixedRecords_) return a.tick == b.tick ? 0 : (a.tick < b.tick ? -1 : 1);
        const double tolerance = tolerant ? 1e-9 * std::max({1.0, std::abs(a.x), std::abs(b.x)}) : 0;
        return std::abs(a.x - b.x) <= tolerance ? 0 : (a.x < b.x ? -1 : 1);
    };
    using SparseAxes = QHash<quint32, bool>;
    QVector<std::optional<SparseAxes>> sparseAxes(graph.size());
    const auto chooseSparseAxes = [&](const Next& left, const Next& right) {
        QHash<quint32, QPair<quint64, quint64>> counts;
        Event a, b;
        bool hasA = left(a), hasB = right(b);
        std::optional<quint32> segment;
        bool startedA = false, startedB = false;
        while (hasA && hasB && error.isEmpty()) {
            const Event key = compare(a, b) <= 0 ? a : b;
            if (!segment || *segment != key.segment) {
                segment = key.segment;
                startedA = startedB = false;
            }
            quint64 countA = 0, countB = 0;
            while (hasA && compare(a, key) == 0) { ++countA; hasA = left(a); }
            while (hasB && compare(b, key) == 0) { ++countB; hasB = right(b); }
            startedA = startedA || countA != 0;
            startedB = startedB || countB != 0;
            // Count only events inside both streams' ranges in this segment.
            if (startedA && startedB && (countA || (hasA && a.segment == key.segment))
                && (countB || (hasB && b.segment == key.segment))) {
                auto& count = counts[key.segment];
                count.first += countA;
                count.second += countB;
            }
        }
        SparseAxes axes;
        for (auto it = counts.cbegin(); it != counts.cend(); ++it)
            axes.insert(it.key(), it.value().first <= it.value().second);
        return axes;
    };
    QVector<Series> output(graph.size());
    for (int target = 0; target < graph.size(); ++target) {
        if (sink && target != -targetSignal - 1) continue;
        quint64 upperRecords = 0;
        qsizetype cursorBytes = 0;
        int expandedNodes = 0;
        std::function<Next(int)> build;
        build = [&](int id) -> Next {
            if (++expandedNodes > 512) { error = QStringLiteral("临时信号依赖过于复杂，请减少重复嵌套"); return {}; }
            if (id >= 0) {
                const StreamFormat* stream = nullptr;
                for (const auto& candidate : format_.streamFormats)
                    if (id >= candidate.firstSignalIndex && id < candidate.firstSignalIndex + candidate.signalCount) stream = &candidate;
                if (!stream) { error = QStringLiteral("临时信号源没有对应数据流"); return {}; }
                auto state = std::make_shared<SourceCursor>();
                state->scale = fixedRecords_ ? fixedScales_.value(stream->streamId) : format_.timestampScale;
                FormatDefinition single;
                single.recordSize = stream->payloadLength; single.endianness = stream->endianness;
                single.signalFormats.push_back(format_.signalFormats[size_t(id)]);
                state->decoder = std::make_unique<RecordDecoder>(single);
                quint32 largestChunk = 0;
                for (const auto& entry : index_) {
                    if (entry.streamId != stream->streamId) continue;
                    if (entry.payloadSize != quint32(stream->payloadLength)) { error = QStringLiteral("临时信号负载长度不符"); return {}; }
                    state->chunks.append(&entry);
                    upperRecords += entry.recordCount;
                    largestChunk = std::max(largestChunk, entry.dataSize);
                }
                cursorBytes += largestChunk;
                if (cursorBytes > budget / 2) { error = QStringLiteral("临时信号依赖超过缓存预算，请减少依赖或提高缓存预算"); return {}; }
                return [&, state](Event& event) {
                    while (state->chunk < state->chunks.size()) {
                        if (cancelled && cancelled()) { error = QStringLiteral("读取已取消"); return false; }
                        const auto& entry = *state->chunks[state->chunk];
                        if (state->bytes.isEmpty()) {
                            if (!ReadMixedChunk(file, entry, state->bytes, error)) return false;
                            ++statistics.readChunks; statistics.readBytes += entry.dataSize;
                        }
                        if (state->record == entry.recordCount) {
                            ++state->chunk; state->record = 0; state->bytes.clear(); continue;
                        }
                        const quint32 record = state->record++;
                        const int prefix = fixedRecords_ ? 0 : 15;
                        const char* bytes = state->bytes.constData() + qsizetype(record) * (prefix + entry.payloadSize);
                        event.segment = entry.segmentId;
                        event.tick = fixedRecords_ ? entry.firstSequence + record : qFromLittleEndian<quint64>(bytes);
                        if (event.tick < entry.firstTimestamp || event.tick > entry.lastTimestamp
                            || (state->hadPrevious && event.segment == state->previous.segment && event.tick < state->previous.tick)) {
                            error = QStringLiteral("流时间戳回退或与索引不符，不能进行时间配对"); return false;
                        }
                        event.x = segmentOffset_.value(event.segment)
                            + double(event.tick - segmentMin_.value(event.segment)) * state->scale;
                        state->previous = event; state->hadPrevious = true;
                        if (!state->decoder->Decode(QByteArrayView(bytes + prefix, entry.payloadSize), state->values, error)) return false;
                        event.y = state->values[0];
                        ++statistics.decodedRecords;
                        return true;
                    }
                    return false;
                };
            }
            const auto node = graph[-id - 1];
            auto state = std::make_shared<PairCursor>();
            const auto initialRecords = upperRecords;
            const auto initialBytes = cursorBytes;
            const auto initialNodes = expandedNodes;
            state->left = build(node.indices[0]); state->right = build(node.indices[1]);
            if (!state->left || !state->right) return {};
            auto& axes = sparseAxes[-id - 1];
            if (node.sparseTimeline && !axes) {
                axes = chooseSparseAxes(state->left, state->right);
                if (!error.isEmpty()) return {};
                // Counting consumes cursors. Reopen them and reuse the chosen axes
                // for downstream expressions and display-window changes in this query.
                state->left = {}; state->right = {};
                upperRecords = initialRecords;
                cursorBytes = initialBytes;
                expandedNodes = initialNodes;
                state->left = build(node.indices[0]); state->right = build(node.indices[1]);
                if (!state->left || !state->right) return {};
            }
            return [&, state, node, axes](Event& event) {
                auto& s = *state;
                if (!s.started) { s.hasA = s.left(s.a); s.hasB = s.right(s.b); s.started = true; }
                if (!error.isEmpty()) return false;
                const auto calculate = [&](double a, double b) {
                    a = node.leftTransform.Apply(a); b = node.rightTransform.Apply(b);
                    const double value = EvaluateSeriesOperation(static_cast<SeriesOperation>(node.operation), a, b);
                    return std::isfinite(value) ? value : qQNaN();
                };
                if (axes) {
                    while (s.hasA && s.hasB && error.isEmpty()) {
                        const quint32 segment = std::min(s.a.segment, s.b.segment);
                        const auto choice = axes->constFind(segment);
                        if (choice == axes->cend() || (*choice ? s.a.segment : s.b.segment) != segment) {
                            if (compare(s.a, s.b) <= 0) s.hasA = s.left(s.a);
                            else s.hasB = s.right(s.b);
                            continue;
                        }
                        const bool useA = *choice;
                        auto& driver = useA ? s.a : s.b;
                        auto& other = useA ? s.b : s.a;
                        auto& hasDriver = useA ? s.hasA : s.hasB;
                        auto& hasOther = useA ? s.hasB : s.hasA;
                        auto& nextDriver = useA ? s.left : s.right;
                        auto& nextOther = useA ? s.right : s.left;
                        auto& previousOther = useA ? s.previousB : s.previousA;
                        auto& hadOther = useA ? s.hadB : s.hadA;
                        event = driver;
                        hasDriver = nextDriver(driver);
                        while (hasOther && compare(other, event) < 0) {
                            previousOther = other;
                            hadOther = true;
                            hasOther = nextOther(other);
                        }
                        if (!hasOther || other.segment != segment) continue;
                        const bool exact = compare(other, event) == 0;
                        if (!exact && (!hadOther || previousOther.segment != segment)) continue;
                        const double otherValue = exact ? other.y : previousOther.y;
                        event.y = useA ? calculate(event.y, otherValue) : calculate(otherValue, event.y);
                        return error.isEmpty();
                    }
                    return false;
                }
                if (node.holdPrevious) {
                    if (!s.hasA || !s.hasB) return false;
                    event = compare(s.a, s.b) <= 0 ? s.a : s.b;
                    while (s.hasA && compare(s.a, event) == 0) { s.previousA = s.a; s.hadA = true; s.hasA = s.left(s.a); }
                    while (s.hasB && compare(s.b, event) == 0) { s.previousB = s.b; s.hadB = true; s.hasB = s.right(s.b); }
                    const double a = s.hadA && s.previousA.segment == event.segment
                        && (!s.hasA || s.a.segment == event.segment || compare(s.previousA, event) == 0) ? s.previousA.y : qQNaN();
                    const double b = s.hadB && s.previousB.segment == event.segment
                        && (!s.hasB || s.b.segment == event.segment || compare(s.previousB, event) == 0) ? s.previousB.y : qQNaN();
                    event.y = calculate(a, b);
                    return error.isEmpty();
                }
                if (node.interpolate) {
                    if (!s.hasA) return false;
                    event = s.a;
                    while (s.hasB && compare(s.b, event, true) < 0) { s.previousB = s.b; s.hadB = true; s.hasB = s.right(s.b); }
                    double b = qQNaN();
                    if (s.hasB && compare(s.b, event, true) == 0) b = s.b.y;
                    else if (s.hasB && s.hadB && s.previousB.segment == event.segment && s.b.segment == event.segment
                             && compare(s.previousB, event) < 0 && compare(event, s.b) < 0) {
                        const double ratio = fixedRecords_ ? (event.x - s.previousB.x) / (s.b.x - s.previousB.x)
                            : double(event.tick - s.previousB.tick) / double(s.b.tick - s.previousB.tick);
                        b = std::lerp(s.previousB.y, s.b.y, ratio);
                    }
                    event.y = calculate(event.y, b); s.hasA = s.left(s.a);
                    return error.isEmpty();
                }
                while (s.hasA && s.hasB && error.isEmpty()) {
                    const int order = compare(s.a, s.b, true);
                    if (order < 0) s.hasA = s.left(s.a);
                    else if (order > 0) s.hasB = s.right(s.b);
                    else {
                        event = s.a; event.y = calculate(s.a.y, s.b.y);
                        s.hasA = s.left(s.a); s.hasB = s.right(s.b);
                        return error.isEmpty();
                    }
                }
                return false;
            };
        };
        Next next = build(-target - 1);
        if (!next || !error.isEmpty()) return false;
        if (sink) {
            Event event;
            while (next(event)) {
                if (event.x > window.maxX) break;
                if (event.x < window.minX) continue;
                if (!sink(targetSignal, event.x, event.y, event.segment, event.tick)) {
                    error = QStringLiteral("写入派生采样失败");
                    return false;
                }
            }
            if (!error.isEmpty()) return false;
            continue;
        }
        // Reserve room for all final curves, including presentation step corners.
        const quint64 capacity = std::max<quint64>(1, quint64(budget / (256 * graph.size())));
        if (std::isfinite(window.maxX) && upperRecords > capacity) {
            // A zoomed interval must regain full resolution, irrespective of total file size.
            quint64 matching = 0;
            Event counted;
            while (next(counted)) {
                if (counted.x > window.maxX) break;
                if (counted.x >= window.minX) ++matching;
            }
            if (!error.isEmpty()) return false;
            next = {};
            upperRecords = 0; cursorBytes = 0; expandedNodes = 0;
            next = build(-target - 1);
            if (!next || !error.isEmpty()) return false;
            upperRecords = matching;
        }
        const quint64 width = std::max<quint64>(1, (upperRecords + capacity - 1) / capacity);
        statistics.reduced = statistics.reduced || width > 1;
        auto& samples = output[target].samples;
        struct Retained { quint64 order; Event event; };
        QVector<Retained> bucket;
        quint64 count = 0;
        const auto flush = [&] {
            std::sort(bucket.begin(), bucket.end(), [](const auto& a, const auto& b) { return a.order < b.order; });
            quint64 previous = std::numeric_limits<quint64>::max();
            for (const auto& p : bucket) if (p.order != previous) { samples.append({p.event.x, p.event.y}); previous = p.order; }
            bucket.clear(); count = 0;
        };
        Event event, previous;
        bool hadPrevious = false;
        while (next(event)) {
            if (event.x > window.maxX) break;
            if (event.x < window.minX) continue;
            if (hadPrevious && (event.segment != previous.segment || std::isfinite(event.y) != std::isfinite(previous.y))) {
                flush();
                if (event.segment != previous.segment) samples.append({event.x, qQNaN()});
            }
            if (count == 0) bucket = {{count, event}, {count, event}, {count, event}, {count, event}};
            else {
                bucket[1] = {count, event};
                if (event.y < bucket[2].event.y) bucket[2] = {count, event};
                if (event.y > bucket[3].event.y) bucket[3] = {count, event};
            }
            ++count;
            if (count >= width) flush();
            previous = event; hadPrevious = true;
            // Highly fragmented input must not silently drop gaps or grow without bound.
            if (samples.size() > budget / (64 * graph.size())) {
                error = QStringLiteral("临时信号有效区间过于碎片化，请缩小显示范围或提高缓存预算"); return false;
            }
        }
        if (!error.isEmpty()) return false;
        flush();
        if (graph[target].holdPrevious) SeriesProcessing::MakeSteps(samples);
    }
    relations = std::move(output);
    return true;
}
} // namespace pat
