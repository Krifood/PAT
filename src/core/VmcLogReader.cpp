#include "core/VmcLogReader.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QSet>
#include <QtEndian>

#include <utility>
#include <cmath>

namespace pat {
namespace {

constexpr qint64 kGlobalHeaderSize = 84;
constexpr int kDescriptorFixedSize = 22;
struct WireLayout {
    bool littleDescriptorLength;
    bool littlePayload;
    int timestampBytes;
    bool littleTimestamp;
    bool hasHaTailMarker;
    int headerSize() const { return 5 + timestampBytes; }
};

constexpr WireLayout Layout(MixedWireFormat format) {
    return format == MixedWireFormat::Aoa ? WireLayout{true, true, 4, true, false}
                                          : WireLayout{false, false, 8, false, true};
}

quint32 RouteKey(quint16 id, quint8 length) {
    return (quint32(id) << 8) | length;
}

bool ReadExact(QFile& file, qint64 size, QByteArray& output, QString& errorMessage) {
    output = file.read(size);
    if (output.size() != size) {
        errorMessage = QStringLiteral("日志在偏移 0x%1 处截断：需要 %2 字节，实际 %3 字节")
                           .arg(file.pos() - output.size(), 0, 16).arg(size).arg(output.size());
        return false;
    }
    return true;
}

bool IsAllByte(QByteArrayView bytes, quint8 expected) {
    for (char byte : bytes) {
        if (quint8(byte) != expected) return false;
    }
    return true;
}

bool ConsumeFfTail(QFile& file, quint64& byteCount, QString& errorMessage,
                   const VmcLogReader::CancelCheck& isCancelled) {
    while (!file.atEnd()) {
        if (isCancelled && isCancelled()) {
            errorMessage = QStringLiteral("日志读取已取消");
            return false;
        }
        const qint64 offset = file.pos();
        const QByteArray tail = file.read(64 * 1024);
        if (tail.isEmpty() && file.error() != QFileDevice::NoError) {
            errorMessage = file.errorString();
            return false;
        }
        for (qsizetype i = 0; i < tail.size(); ++i) {
            if (quint8(tail[i]) != 0xFF) {
                errorMessage = QStringLiteral("数据尾部包含非 FF 字节，偏移 0x%1")
                                   .arg(offset + i, 0, 16);
                return false;
            }
        }
        byteCount += static_cast<quint64>(tail.size());
    }
    return true;
}

int SourceTypeSize(const QString& sourceType, QString& valueType) {
    const QString type = sourceType.toLower();
    if (type == QStringLiteral("u8")) { valueType = QStringLiteral("uint8"); return 1; }
    if (type == QStringLiteral("i8")) { valueType = QStringLiteral("int8"); return 1; }
    if (type == QStringLiteral("u16")) { valueType = QStringLiteral("uint16"); return 2; }
    if (type == QStringLiteral("i16")) { valueType = QStringLiteral("int16"); return 2; }
    if (type == QStringLiteral("u32")) { valueType = QStringLiteral("uint32"); return 4; }
    if (type == QStringLiteral("i32")) { valueType = QStringLiteral("int32"); return 4; }
    if (type == QStringLiteral("u64")) { valueType = QStringLiteral("uint64"); return 8; }
    if (type == QStringLiteral("i64")) { valueType = QStringLiteral("int64"); return 8; }
    // The source format uses r16 and r32 for IEEE-754 single precision.
    if (type == QStringLiteral("r16") || type == QStringLiteral("r32")) {
        valueType = QStringLiteral("float32");
        return 4;
    }
    if (type == QStringLiteral("r64")) { valueType = QStringLiteral("float64"); return 8; }
    return 0;
}

bool ParseDescriptor(const QByteArray& fixed, const QByteArray& sourceFormat,
                     VmcStreamDescriptor& descriptor, QString& errorMessage) {
    descriptor.sourceControl = quint8(fixed[1]);
    descriptor.messageId = qFromLittleEndian<quint16>(
        reinterpret_cast<const uchar*>(fixed.constData() + 2));
    descriptor.topic = QString::fromLatin1(fixed.mid(4, 16).split('\0').first()).trimmed();
    descriptor.sourceFormat = sourceFormat;
    if (descriptor.topic.isEmpty()) {
        errorMessage = QStringLiteral("消息 0x%1 的 topic 为空")
                           .arg(descriptor.messageId, 4, 16, QLatin1Char('0'));
        return false;
    }

    QHash<QString, int> nameCounts;
    int byteOffset = 0;
    const auto fields = QString::fromLatin1(sourceFormat).split(',', Qt::SkipEmptyParts);
    for (const QString& text : fields) {
        const int separator = text.lastIndexOf('@');
        if (separator <= 0 || separator == text.size() - 1) {
            errorMessage = QStringLiteral("消息 0x%1 的字段描述非法：%2")
                               .arg(descriptor.messageId, 4, 16, QLatin1Char('0')).arg(text);
            return false;
        }
        VmcFieldDefinition field;
        field.sourceName = text.left(separator).trimmed();
        field.sourceType = text.mid(separator + 1).trimmed().toLower();
        const int suffix = field.sourceType.indexOf('_');
        field.byteSize = SourceTypeSize(field.sourceType.left(suffix), field.valueType);
        if (suffix >= 0) {
            bool ok = false;
            field.scale = field.sourceType.mid(suffix + 1).toDouble(&ok);
            if (!ok || !std::isfinite(field.scale)) field.byteSize = 0;
        }
        if (field.sourceName.isEmpty() || field.byteSize == 0) {
            errorMessage = QStringLiteral("消息 0x%1 的字段或类型不支持：%2")
                               .arg(descriptor.messageId, 4, 16, QLatin1Char('0')).arg(text);
            return false;
        }
        const int occurrence = ++nameCounts[field.sourceName];
        field.name = occurrence == 1 ? field.sourceName
                                     : QStringLiteral("%1_%2").arg(field.sourceName).arg(occurrence);
        field.byteOffset = byteOffset;
        byteOffset += field.byteSize;
        descriptor.fields.append(field);
    }
    if (descriptor.fields.isEmpty() || byteOffset > 255) {
        errorMessage = QStringLiteral("消息 0x%1 的字段为空或负载超过 255 字节")
                           .arg(descriptor.messageId, 4, 16, QLatin1Char('0'));
        return false;
    }
    descriptor.payloadLength = byteOffset;

    QByteArray signature;
    if (descriptor.littleEndian) signature.append("AOA-LE:");
    signature.append(char(descriptor.sourceControl));
    signature.append(char(descriptor.messageId & 0xff));
    signature.append(char(descriptor.messageId >> 8));
    signature.append(descriptor.topic.toUtf8());
    signature.append('\0');
    signature.append(sourceFormat);
    signature.append(char(descriptor.payloadLength));
    descriptor.structureSha256 = QCryptographicHash::hash(signature, QCryptographicHash::Sha256);
    return true;
}

bool ReadLayout(QFile& file, MixedWireFormat format, VmcSourceHeader& outHeader, QString& errorMessage) {
    if (!file.seek(0)) return false;
    VmcSourceHeader parsed;
    if (!ReadExact(file, kGlobalHeaderSize, parsed.globalHeader, errorMessage)) return false;
    parsed.wireFormat = format;
    const auto layout = Layout(format);
    QMap<quint32, QVector<int>> candidates;
    while (true) {
        const QByteArray marker = file.peek(1);
        if (marker.isEmpty() || quint8(marker[0]) != 0xA5) break;
        QByteArray fixed;
        if (!ReadExact(file, kDescriptorFixedSize, fixed, errorMessage)) return false;
        const auto* lengthBytes = fixed.constData() + 20;
        const quint16 formatLength = layout.littleDescriptorLength
            ? qFromLittleEndian<quint16>(lengthBytes) : qFromBigEndian<quint16>(lengthBytes);
        if (formatLength == 0 || formatLength > 16384) {
            errorMessage = QStringLiteral("描述表 format_length 非法：%1").arg(formatLength);
            return false;
        }
        QByteArray sourceFormat;
        if (!ReadExact(file, formatLength, sourceFormat, errorMessage)) return false;
        VmcStreamDescriptor descriptor;
        descriptor.littleEndian = layout.littlePayload;
        if (!ParseDescriptor(fixed, sourceFormat, descriptor, errorMessage)) return false;
        const int index = parsed.descriptors.size();
        if (!parsed.firstDescriptorById.contains(descriptor.messageId))
            parsed.firstDescriptorById.insert(descriptor.messageId, index);
        candidates[RouteKey(descriptor.messageId, descriptor.payloadLength)].append(index);
        parsed.descriptors.append(std::move(descriptor));
    }
    if (parsed.descriptors.isEmpty()) {
        errorMessage = QStringLiteral("未找到 A5 描述表");
        return false;
    }
    parsed.dataOffset = file.pos();
    if (file.peek(1).isEmpty() || quint8(file.peek(1)[0]) != 0x5A) {
        errorMessage = QStringLiteral("描述表后未找到 5A 数据帧");
        return false;
    }
    for (auto it = candidates.cbegin(); it != candidates.cend(); ++it) {
        const auto& indices = it.value();
        int index = indices.first();
        if (indices.size() > 1) {
            auto shared = parsed.descriptors[index];
            QByteArray signatures("ambiguous:");
            bool sameLayout = true;
            for (int candidate : indices) {
                const auto& d = parsed.descriptors[candidate];
                shared.candidateTopics.append(d.topic);
                signatures.append(d.structureSha256);
                sameLayout &= d.sourceFormat == shared.sourceFormat;
            }
            shared.topic = QStringLiteral("来源待定 (%1)").arg(shared.candidateTopics.join(" / "));
            if (!sameLayout) {
                shared.fields.clear();
                shared.sourceFormat.clear();
                for (int offset = 0; offset < shared.payloadLength; ++offset) {
                    const QString name = QStringLiteral("byte_%1").arg(offset);
                    shared.fields.append({name, name, "u8", "uint8", offset, 1});
                }
            }
            shared.structureSha256 = QCryptographicHash::hash(signatures, QCryptographicHash::Sha256);
            index = parsed.descriptors.size();
            parsed.descriptors.append(std::move(shared));
        }
        parsed.routeByIdAndLength.insert(it.key(), index);
    }
    outHeader = std::move(parsed);
    return true;
}

}  // namespace

bool VmcLogReader::ReadHeader(const QString& path, VmcSourceHeader& outHeader,
                              QString& errorMessage) const {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        errorMessage = QStringLiteral("无法打开 VMC 日志：%1").arg(path);
        return false;
    }
    if (file.size() < kGlobalHeaderSize + kDescriptorFixedSize) {
        errorMessage = QStringLiteral("VMC 日志过短：%1").arg(path);
        return false;
    }

    VmcSourceHeader legacy, aoa;
    QString legacyError, aoaError;
    bool legacyOk = ReadLayout(file, MixedWireFormat::HaVmc, legacy, legacyError);
    bool aoaOk = ReadLayout(file, MixedWireFormat::Aoa, aoa, aoaError);
    if (legacyOk && aoaOk) {
        // A byte-symmetric descriptor length can be valid in both layouts.
        const auto matchesRecords = [&](const VmcSourceHeader& h) {
            if (!file.seek(h.dataOffset)) return false;
            const int size = Layout(h.wireFormat).headerSize();
            for (int n = 0; n < 8 && !file.atEnd(); ++n) {
                const QByteArray frame = file.read(size);
                if (frame.size() != size || quint8(frame.front()) != 0x5A) return false;
                const int length = quint8(frame.back());
                const auto id = qFromLittleEndian<quint16>(frame.constData() + 2);
                if (h.firstDescriptorById.contains(id) && !h.routeByIdAndLength.contains(RouteKey(id, length))) return false;
                if (length > file.bytesAvailable() || !file.seek(file.pos() + length)) return false;
                if (file.peek(1) == QByteArray(1, char(0xFF))) break;
            }
            return true;
        };
        legacyOk = matchesRecords(legacy);
        aoaOk = matchesRecords(aoa);
    }
    if (legacyOk == aoaOk) {
        errorMessage = legacyOk ? QStringLiteral("日志匹配两种布局，无法唯一识别")
            : QStringLiteral("HA/VMC：%1；AOA：%2").arg(legacyError, aoaError);
        return false;
    }
    outHeader = legacyOk ? std::move(legacy) : std::move(aoa);
    return true;
}

bool VmcLogReader::VisitRecords(const QString& path, const VmcSourceHeader& header,
                                const RecordVisitor& visitor, VmcReadSummary& outSummary,
                                QString& errorMessage, const CancelCheck& isCancelled) const {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(header.dataOffset)) {
        errorMessage = QStringLiteral("无法定位 VMC 数据区：%1").arg(path);
        return false;
    }
    const auto layout = Layout(header.wireFormat);
    const int recordHeaderSize = layout.headerSize();
    VmcReadSummary summary;
    // A recovered boundary must be a complete known frame, followed by another
    // complete known frame or a verified EOF/FF tail. Never guess from 5A alone.
    const auto completeFrameEnd = [&](qint64 offset) -> qint64 {
        if (!file.seek(offset)) return -1;
        const QByteArray bytes = file.read(recordHeaderSize);
        if (bytes.size() != recordHeaderSize || quint8(bytes[0]) != 0x5A) return -1;
        const auto id = qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(bytes.constData()+2));
        if (!header.routeByIdAndLength.contains(RouteKey(id, quint8(bytes.back())))) return -1;
        const qint64 end = offset + recordHeaderSize + quint8(bytes.back());
        return end <= file.size() ? end : -1;
    };
    const auto recover = [&](qint64 from) -> qint64 {
        for (qint64 base = from; base < file.size(); base += 65536) {
            if (isCancelled && isCancelled()) return -2;
            if (!file.seek(base)) return -2;
            const QByteArray block = file.read(65536);
            if (block.isEmpty()) return file.error() == QFileDevice::NoError ? -1 : -2;
            for (qsizetype i = block.indexOf(char(0x5A)); i >= 0; i = block.indexOf(char(0x5A), i+1)) {
                const qint64 candidate = base+i;
                const qint64 end = completeFrameEnd(candidate);
                if (end < 0) continue;
                if (end == file.size() || completeFrameEnd(end) >= 0) return candidate;
                // A final valid data frame may be followed by an untyped metadata
                // frame. Accept it only when its complete body ends at EOF/FF tail.
                file.seek(end);
                const QByteArray next = file.read(recordHeaderSize);
                if (next.size() == recordHeaderSize && quint8(next[0]) == 0x5A) {
                    const auto nextId = qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(next.constData()+2));
                    const bool metadata = !header.firstDescriptorById.contains(nextId);
                    const auto nextDescriptor = header.firstDescriptorById.constFind(nextId);
                    const bool terminal = layout.hasHaTailMarker && nextDescriptor != header.firstDescriptorById.constEnd()
                        && !header.routeByIdAndLength.contains(RouteKey(nextId, 255))
                        && IsAllByte(QByteArrayView(next).sliced(4, 9), 0xFF);
                    const qint64 suffix = end + recordHeaderSize + (terminal ? 0 : quint8(next.back()));
                    if ((metadata || terminal) && suffix <= file.size()) {
                        file.seek(suffix);
                        quint64 ignored = 0;
                        QString tailError;
                        if (ConsumeFfTail(file, ignored, tailError, isCancelled)) return candidate;
                    }
                }
                file.seek(end);
                if (file.peek(1) == QByteArray(1, char(0xFF))) {
                    quint64 ignored = 0;
                    QString tailError;
                    if (ConsumeFfTail(file, ignored, tailError, isCancelled)) return candidate;
                }
            }
        }
        return -1;
    };
    while (!file.atEnd()) {
        if (isCancelled && isCancelled()) {
            errorMessage = QStringLiteral("日志读取已取消");
            return false;
        }
        const QByteArray marker = file.peek(1);
        if (marker.isEmpty()) break;
        if (quint8(marker[0]) == 0xFF) {
            if (!ConsumeFfTail(file, summary.trailingFillBytes, errorMessage, isCancelled)) return false;
            break;
        }
        const qint64 recordOffset = file.pos();
        if (quint8(marker[0]) != 0x5A) {
            // The next frame may begin just one byte after the damaged boundary.
            // Do not trust any header fields from an unsynchronized position.
            const qint64 next = recover(recordOffset + 1);
            if (next == -2 || (isCancelled && isCancelled()) || file.error() != QFileDevice::NoError) {
                errorMessage = isCancelled && isCancelled() ? QStringLiteral("日志读取已取消") : file.errorString();
                return false;
            }
            const qint64 skipped = (next >= 0 ? next : file.size()) - recordOffset;
            ++summary.skippedRegions;
            summary.skippedBytes += skipped;
            if (summary.faults.size() < 10000) {
                VmcReadSummary::Fault fault;
                fault.offset = recordOffset;
                fault.skippedBytes = skipped;
                fault.resumed = next >= 0;
                fault.kind = QStringLiteral("invalid_sync");
                fault.observedSync = quint8(marker[0]);
                summary.faults.append(fault);
            }
            if (next < 0) break;
            if (!file.seek(next)) { errorMessage = file.errorString(); return false; }
            continue;
        }
        QByteArray fixed;
        if (!ReadExact(file, recordHeaderSize, fixed, errorMessage)) return false;
        const quint16 candidateMessageId = qFromLittleEndian<quint16>(
            reinterpret_cast<const uchar*>(fixed.constData() + 2));
        const auto descriptorIt = header.firstDescriptorById.constFind(candidateMessageId);
        // Some HA/VMC loggers close the data region with a record-shaped sentinel:
        // 5A, control/id, an all-FF timestamp and an FF payload length, followed only by FF.
        // Require a known ID whose declared payload is not 255 bytes, then accept the marker
        // exclusively at EOF; the same byte pattern in the middle remains corruption.
        if (layout.hasHaTailMarker && descriptorIt != header.firstDescriptorById.constEnd()
            && !header.routeByIdAndLength.contains(RouteKey(candidateMessageId, 255))
            && IsAllByte(QByteArrayView(fixed).sliced(4, 9), 0xFF)) {
            summary.terminalMarkerBytes = recordHeaderSize;
            if (!ConsumeFfTail(file, summary.trailingFillBytes, errorMessage, isCancelled)) return false;
            break;
        }
        // Some loggers stop writing inside the timestamp. Only recover a known,
        // non-255-byte message whose timestamp ends in FF and whose length is FF.
        // Verify EVERY remaining byte before discarding this incomplete record;
        // a matching pattern inside the data region is still corruption.
        if (layout.hasHaTailMarker && descriptorIt != header.firstDescriptorById.constEnd()
            && !header.routeByIdAndLength.contains(RouteKey(candidateMessageId, 255))
            && quint8(fixed[11]) == 0xFF && quint8(fixed.back()) == 0xFF) {
            quint64 tailBytes = 0;
            if (!ConsumeFfTail(file, tailBytes, errorMessage, isCancelled)) return false;
            summary.discardedTailRecords = 1;
            summary.discardedTailBytes = recordHeaderSize + tailBytes;
            summary.discardedTailOffset = recordOffset;
            break;
        }
        VmcRecord record;
        record.sourceControl = quint8(fixed[1]);
        record.messageId = candidateMessageId;
        const auto* timeBytes = fixed.constData() + 4;
        if (layout.timestampBytes == 4)
            record.timestamp = layout.littleTimestamp ? qFromLittleEndian<quint32>(timeBytes) : qFromBigEndian<quint32>(timeBytes);
        else
            record.timestamp = layout.littleTimestamp ? qFromLittleEndian<quint64>(timeBytes) : qFromBigEndian<quint64>(timeBytes);
        record.sourceOffset = recordOffset;
        record.sourceSequence = summary.recordCount;
        const int payloadLength = quint8(fixed.back());
        const int route = header.routeByIdAndLength.value(RouteKey(candidateMessageId, payloadLength), -1);
        if (descriptorIt != header.firstDescriptorById.constEnd() && route < 0) {
            const qint64 next = recover(recordOffset + recordHeaderSize);
            if (next == -2 || (isCancelled && isCancelled()) || file.error() != QFileDevice::NoError) {
                errorMessage = isCancelled && isCancelled() ? QStringLiteral("日志读取已取消") : file.errorString();
                return false;
            }
            const qint64 skipped = (next >= 0 ? next : file.size()) - recordOffset;
            ++summary.skippedRegions;
            summary.skippedBytes += skipped;
            if (summary.faults.size() < 10000) summary.faults.append({recordOffset, skipped,
                candidateMessageId, payloadLength, header.descriptors[*descriptorIt].payloadLength, next >= 0});
            if (next < 0) break;
            file.seek(next);
            continue;
        }
        if (!ReadExact(file, payloadLength, record.payload, errorMessage)) return false;

        const VmcStreamDescriptor* descriptor = nullptr;
        if (route >= 0) {
            descriptor = &header.descriptors[route];
            if (!descriptor->candidateTopics.isEmpty()) ++summary.ambiguousRecords;
            ++summary.routedRecordCount;
        } else {
            ++summary.metadataRecordCount;
        }
        ++summary.recordCount;
        if (visitor && !visitor(record, descriptor)) {
            errorMessage = QStringLiteral("VMC 记录处理被终止，源序号 %1").arg(record.sourceSequence);
            return false;
        }
    }
    outSummary = summary;
    return true;
}

bool VmcLogReader::Inspect(const QString& path, VmcLogInspection& outInspection,
                           QString& errorMessage, const CancelCheck& isCancelled) const {
    VmcSourceHeader header;
    if (!ReadHeader(path, header, errorMessage)) return false;

    VmcLogInspection inspection;
    inspection.sourceBytes = QFileInfo(path).size();
    inspection.wireFormat = header.wireFormat;
    for (const auto& descriptor : header.descriptors) {
        if (!descriptor.candidateTopics.isEmpty()) continue;
        ++inspection.descriptorCount;
        inspection.fieldCount += descriptor.fields.size();
    }
    QSet<const VmcStreamDescriptor*> activeStreams;
    VmcReadSummary summary;
    const bool visited = VisitRecords(
        path, header,
        [&](const VmcRecord& record, const VmcStreamDescriptor* descriptor) {
            if (isCancelled && isCancelled()) return false;
            if (descriptor) {
                activeStreams.insert(descriptor);
                inspection.estimatedConvertedDataBytes += quint64(15 + record.payload.size()
                    + (descriptor->candidateTopics.isEmpty() ? 0 : 8));
            }
            return true;
        }, summary, errorMessage, isCancelled);
    if (!visited) {
        if (isCancelled && isCancelled()) errorMessage = QStringLiteral("日志扫描已取消");
        return false;
    }
    inspection.activeStreamCount = activeStreams.size();
    inspection.summary = summary;
    outInspection = std::move(inspection);
    return true;
}

}  // namespace pat
