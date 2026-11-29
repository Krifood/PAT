#include "core/SeriesProcessing.h"

#include <QtGlobal>

#include <algorithm>
#include <cmath>

namespace pat {

QString SeriesOperationSymbol(SeriesOperation operation) {
    switch (operation) {
    case SeriesOperation::Difference: return QStringLiteral("-");
    case SeriesOperation::Sum: return QStringLiteral("+");
    case SeriesOperation::Multiply: return QStringLiteral("×");
    case SeriesOperation::Divide: return QStringLiteral("÷");
    }
    return {};
}

double EvaluateSeriesOperation(SeriesOperation operation, double left, double right) {
    if (!std::isfinite(left) || !std::isfinite(right)) return qQNaN();
    switch (operation) {
    case SeriesOperation::Difference: return left - right;
    case SeriesOperation::Sum: return left + right;
    case SeriesOperation::Multiply: return left * right;
    case SeriesOperation::Divide: return right == 0.0 ? qQNaN() : left / right;
    }
    return qQNaN();
}

bool DisplayTransform::IsIdentity() const {
    return qFuzzyCompare(scale, 1.0) && qFuzzyIsNull(offset);
}

void SeriesProcessing::Reset(const FormatDefinition& format) {
    format_ = format;
    transforms_.clear();
    definitions_.clear();
    derivedSeries_.clear();
}

DisplayTransform SeriesProcessing::Transform(int signalIndex) const {
    return transforms_.value(signalIndex, DisplayTransform{});
}

void SeriesProcessing::SetTransform(int signalIndex, const DisplayTransform& transform) {
    if (signalIndex < 0 || signalIndex >= static_cast<int>(format_.signalFormats.size())) return;
    if (transform.IsIdentity()) transforms_.remove(signalIndex);
    else transforms_.insert(signalIndex, transform);
}

void SeriesProcessing::ResetTransform(int signalIndex) {
    transforms_.remove(signalIndex);
}

bool SeriesProcessing::AddDifference(int leftSignal, int rightSignal, QString& errorMessage) {
    return AddDerived(leftSignal, rightSignal, SeriesOperation::Difference, errorMessage);
}

bool SeriesProcessing::AddSum(int leftSignal, int rightSignal, QString& errorMessage) {
    return AddDerived(leftSignal, rightSignal, SeriesOperation::Sum, errorMessage);
}

bool SeriesProcessing::AddDerived(int leftSignal, int rightSignal, SeriesOperation operation,
                                  QString& errorMessage, bool interpolate, bool holdPrevious,
                                  DisplayTransform leftTransform, DisplayTransform rightTransform,
                                  bool sparseTimeline) {
    errorMessage.clear();
    if (int(interpolate) + int(holdPrevious) + int(sparseTimeline) > 1) {
        errorMessage = QStringLiteral("请选择一种时间对齐模式");
        return false;
    }
    const int count = static_cast<int>(format_.signalFormats.size());
    const auto valid = [&](int id) { return id >= 0 ? id < count : id >= -definitions_.size(); };
    if (!valid(leftSignal) || !valid(rightSignal)) {
        errorMessage = QStringLiteral("派生信号索引无效");
        return false;
    }
    const bool additive = operation == SeriesOperation::Difference || operation == SeriesOperation::Sum;
    if (additive && leftSignal == rightSignal && leftTransform == rightTransform) {
        errorMessage = QStringLiteral("请选择两个不同的信号");
        return false;
    }
    if (!std::isfinite(leftTransform.scale) || !std::isfinite(leftTransform.offset)
        || !std::isfinite(rightTransform.scale) || !std::isfinite(rightTransform.offset)) {
        errorMessage = QStringLiteral("倍率和偏移必须为有限数值"); return false;
    }
    if (definitions_.size() >= 128) { errorMessage = QStringLiteral("临时信号最多 128 条，请清空后重新创建"); return false; }
    const auto field = [&](int id) {
        if (id >= 0) return format_.signalFormats[size_t(id)];
        SignalFormat signal;
        signal.name = QStringLiteral("临时 #%1").arg(-id);
        signal.description.clear();
        signal.unit = definitions_[DerivedStorageIndex(id)].unit;
        return signal;
    };
    const auto left = field(leftSignal), right = field(rightSignal);
    if (additive && left.unit != right.unit) {
        errorMessage = QStringLiteral("两个信号单位不同（%1 / %2），不能直接运算")
                           .arg(left.unit.isEmpty() ? QStringLiteral("无单位") : left.unit,
                                right.unit.isEmpty() ? QStringLiteral("无单位") : right.unit);
        return false;
    }
    for (const auto& existing : definitions_) {
        if (existing.leftSignal == leftSignal && existing.rightSignal == rightSignal
            && existing.operation == operation && existing.interpolate == interpolate
            && existing.holdPrevious == holdPrevious && existing.sparseTimeline == sparseTimeline
            && existing.leftTransform == leftTransform && existing.rightTransform == rightTransform) {
            errorMessage = QStringLiteral("该关系图已经存在");
            return false;
        }
    }

    DerivedSeriesDefinition definition;
    definition.leftSignal = leftSignal;
    definition.rightSignal = rightSignal;
    definition.operation = operation;
    definition.interpolate = interpolate;
    definition.holdPrevious = holdPrevious;
    definition.sparseTimeline = sparseTimeline;
    definition.leftTransform = leftTransform;
    definition.rightTransform = rightTransform;
    QString operationName;
    switch (operation) {
    case SeriesOperation::Difference: operationName = QStringLiteral("差值"); break;
    case SeriesOperation::Sum: operationName = QStringLiteral("和值"); break;
    case SeriesOperation::Multiply: operationName = QStringLiteral("乘积"); break;
    case SeriesOperation::Divide: operationName = QStringLiteral("商"); break;
    }
    const QString symbol = SeriesOperationSymbol(operation);
    definition.title = QStringLiteral("%1: %2 %3 %4（来源: %5、%6）")
                           .arg(operationName, left.DisplayName(), symbol, right.DisplayName(),
                                left.QualifiedDisplayName(), right.QualifiedDisplayName());
    definition.unit = left.unit;
    if (operation == SeriesOperation::Multiply && !right.unit.isEmpty()) {
        definition.unit = left.unit.isEmpty() ? right.unit : left.unit + QStringLiteral("·") + right.unit;
    } else if (operation == SeriesOperation::Divide) {
        if (left.unit == right.unit) definition.unit.clear();
        else if (!right.unit.isEmpty()) {
            const QString numerator = left.unit.isEmpty() ? QStringLiteral("1") : left.unit;
            definition.unit = QStringLiteral("%1/(%2)").arg(numerator, right.unit);
        }
    }
    if (!leftTransform.IsIdentity() || !rightTransform.IsIdentity())
        definition.title = QStringLiteral("(%1 × %2 + %3) %4 (%5 × %6 + %7)")
            .arg(left.QualifiedDisplayName()).arg(leftTransform.scale).arg(leftTransform.offset)
            .arg(symbol, right.QualifiedDisplayName()).arg(rightTransform.scale).arg(rightTransform.offset);
    if (interpolate) definition.title += QStringLiteral(" [B 按 A 时间线性插值]");
    if (holdPrevious) definition.title += QStringLiteral(" [共同时间轴·前值保持]");
    if (sparseTimeline) definition.title += QStringLiteral(" [稀疏时间轴]");
    definitions_.append(definition);
    InitializeDerivedSeries();
    return true;
}

void SeriesProcessing::RemoveDerivedSignal(int displayIndex) {
    const int index = DerivedStorageIndex(displayIndex);
    if (displayIndex >= 0 || index < 0 || index >= definitions_.size()) return;
    // Closing a plot must not invalidate IDs used by downstream expressions.
    definitions_[index].visible = false;
}

void SeriesProcessing::ClearDerivedSignals() {
    definitions_.clear();
    derivedSeries_.clear();
}

void SeriesProcessing::InitializeDerivedSeries() {
    derivedSeries_.resize(definitions_.size());
    for (int i = 0; i < definitions_.size(); ++i) {
        derivedSeries_[i].name = definitions_[i].title;
        derivedSeries_[i].unit = definitions_[i].unit;
    }
}

void SeriesProcessing::RebuildDerived(const QVector<Series>& source, bool makeDisplaySteps) {
    InitializeDerivedSeries();
    ClearDerivedSamples();
    for (int definitionIndex = 0; definitionIndex < definitions_.size(); ++definitionIndex) {
        const auto& definition = definitions_[definitionIndex];
        if (definition.leftSignal >= source.size() || definition.rightSignal >= source.size()) continue;
        const auto samples = [&](int id) -> const QVector<QPointF>& {
            return id >= 0 ? source[id].samples : derivedSeries_[DerivedStorageIndex(id)].samples;
        };
        const auto& left = samples(definition.leftSignal);
        const auto& right = samples(definition.rightSignal);
        const auto evaluate = [&](double a, double b) {
            a = definition.leftTransform.Apply(a); b = definition.rightTransform.Apply(b);
            return EvaluateSeriesOperation(definition.operation, a, b);
        };
        auto& output = derivedSeries_[definitionIndex].samples;
        output.reserve(std::min(left.size(), right.size()));

        if (definition.sparseTimeline) {
            if (left.isEmpty() || right.isEmpty()) continue;
            const double start = std::max(left.front().x(), right.front().x());
            const double end = std::min(left.back().x(), right.back().x());
            if (start > end) continue;
            const auto first = [&](const auto& points) {
                return std::lower_bound(points.cbegin(), points.cend(), start,
                    [](const QPointF& point, double time) { return point.x() < time; });
            };
            const auto last = [&](const auto& points) {
                return std::upper_bound(points.cbegin(), points.cend(), end,
                    [](double time, const QPointF& point) { return time < point.x(); });
            };
            const auto aFirst = first(left), aLast = last(left);
            const auto bFirst = first(right), bLast = last(right);
            const bool useA = aLast - aFirst <= bLast - bFirst;
            const auto& other = useA ? right : left;
            auto next = first(other);
            const auto stop = useA ? aLast : bLast;
            for (auto point = useA ? aFirst : bFirst; point != stop; ++point) {
                while (next != other.cend() && next->x() < point->x()) ++next;
                const double otherValue = next != other.cend() && next->x() == point->x()
                    ? next->y() : std::prev(next)->y();
                const double result = useA ? evaluate(point->y(), otherValue) : evaluate(otherValue, point->y());
                output.append({point->x(), std::isfinite(result) ? result : qQNaN()});
            }
            continue;
        }
        if (definition.holdPrevious) {
            qsizetype a = 0, b = 0;
            double lastA = qQNaN(), lastB = qQNaN();
            while (a < left.size() && b < right.size()) {
                const double x = std::min(left[a].x(), right[b].x());
                while (a < left.size() && left[a].x() <= x) lastA = left[a++].y();
                while (b < right.size() && right[b].x() <= x) lastB = right[b++].y();
                const double value = evaluate(lastA, lastB);
                output.append({x, std::isfinite(value) ? value : qQNaN()});
            }
            continue;
        }
        if (definition.interpolate) {
            qsizetype next = 0;
            for (const auto& point : left) {
                if (!std::isfinite(point.x()) || !std::isfinite(point.y())) continue;
                while (next < right.size() && right[next].x() < point.x()) ++next;
                if (next == right.size()) break; // Never extrapolate.
                double value = qQNaN();
                if (right[next].x() == point.x()) value = right[next].y();
                else if (next > 0 && right[next - 1].x() < point.x()
                         && std::isfinite(right[next - 1].y()) && std::isfinite(right[next].y())) {
                    const double ratio = (point.x() - right[next - 1].x())
                        / (right[next].x() - right[next - 1].x());
                    value = std::lerp(right[next - 1].y(), right[next].y(), ratio);
                }
                const double result = evaluate(point.y(), value);
                // Missing brackets break the curve rather than connecting across missing data.
                output.append({point.x(), std::isfinite(result) ? result : qQNaN()});
            }
            continue;
        }

        qsizetype leftIndex = 0;
        qsizetype rightIndex = 0;
        while (leftIndex < left.size() && rightIndex < right.size()) {
            const double leftX = left[leftIndex].x();
            const double rightX = right[rightIndex].x();
            const double tolerance = 1e-9 * std::max({1.0, std::abs(leftX), std::abs(rightX)});
            if (std::abs(leftX - rightX) <= tolerance) {
                const double value = evaluate(left[leftIndex].y(), right[rightIndex].y());
                if (std::isfinite(value) || definition.operation == SeriesOperation::Divide)
                    output.append({leftX, std::isfinite(value) ? value : qQNaN()});
                ++leftIndex;
                ++rightIndex;
            } else if (leftX < rightX) {
                ++leftIndex;
            } else {
                ++rightIndex;
            }
        }
    }
    // Step corners are presentation-only and never feed downstream arithmetic.
    for (int i = 0; i < definitions_.size(); ++i)
        if (makeDisplaySteps && definitions_[i].holdPrevious) MakeSteps(derivedSeries_[i].samples);
}

void SeriesProcessing::MakeSteps(QVector<QPointF>& samples) {
    QVector<QPointF> steps;
    steps.reserve(samples.size() * 2);
    for (const auto& point : samples) {
        if (!steps.isEmpty() && std::isfinite(steps.last().y()) && std::isfinite(point.y())
            && point.x() > steps.last().x()) steps.append({point.x(), steps.last().y()});
        steps.append(point);
    }
    samples = std::move(steps);
}

void SeriesProcessing::SetDerivedSamples(const QVector<Series>& samples) {
    InitializeDerivedSeries();
    ClearDerivedSamples();
    for (int i = 0; i < std::min(samples.size(), derivedSeries_.size()); ++i)
        derivedSeries_[i].samples = samples[i].samples;
}

void SeriesProcessing::ClearDerivedSamples() {
    for (auto& series : derivedSeries_) series.samples.clear();
}

void SeriesProcessing::AppendLive(quint64 sampleIndex, const QVector<double>& values,
                                  int maxSamplesPerSignal) {
    maxSamplesPerSignal = std::max(1, maxSamplesPerSignal);
    QVector<double> computed(definitions_.size(), qQNaN());
    for (int i = 0; i < definitions_.size(); ++i) {
        const auto& definition = definitions_[i];
        if (definition.leftSignal >= values.size() || definition.rightSignal >= values.size()) continue;
        const auto input = [&](int id) { return id >= 0 ? values[id] : computed[DerivedStorageIndex(id)]; };
        const double a = definition.leftTransform.Apply(input(definition.leftSignal));
        const double b = definition.rightTransform.Apply(input(definition.rightSignal));
        const double value = EvaluateSeriesOperation(definition.operation, a, b);
        computed[i] = value;
        if (!std::isfinite(value) && definition.operation != SeriesOperation::Divide) continue;
        auto& samples = derivedSeries_[i].samples;
        if (definition.holdPrevious && !samples.isEmpty() && samples.last().x() < double(sampleIndex))
            samples.append({double(sampleIndex), samples.last().y()});
        samples.append({static_cast<double>(sampleIndex), std::isfinite(value) ? value : qQNaN()});
        if (samples.size() > maxSamplesPerSignal) {
            samples.remove(0, samples.size() - maxSamplesPerSignal);
        }
    }
}

}  // namespace pat
