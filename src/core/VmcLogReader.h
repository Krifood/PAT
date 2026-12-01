#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

#include <functional>

namespace pat {

enum class MixedWireFormat { HaVmc, Aoa };

struct VmcFieldDefinition {
    QString name;
    QString sourceName;
    QString sourceType;
    QString valueType;
    int byteOffset = 0;
    int byteSize = 0;
    double scale = 1.0;
};

struct VmcStreamDescriptor {
    quint8 sourceControl = 0;
    quint16 messageId = 0;
    QString topic;
    QByteArray sourceFormat;
    QVector<VmcFieldDefinition> fields;
    int payloadLength = 0;
    QByteArray structureSha256;
    bool littleEndian = false;
    QStringList candidateTopics;
};

struct VmcSourceHeader {
    QByteArray globalHeader;
    QVector<VmcStreamDescriptor> descriptors;
    MixedWireFormat wireFormat = MixedWireFormat::HaVmc;
    QHash<quint16, int> firstDescriptorById;
    QHash<quint32, int> routeByIdAndLength;
    qint64 dataOffset = 0;
};

struct VmcRecord {
    quint8 sourceControl = 0;
    quint16 messageId = 0;
    quint64 timestamp = 0;
    quint64 sourceSequence = 0;
    QByteArray payload;
    qint64 sourceOffset = 0;
};

struct VmcReadSummary {
    struct Fault {
        qint64 offset = 0;
        qint64 skippedBytes = 0;
        quint16 messageId = 0;
        int declaredLength = 0;
        int expectedLength = 0;
        bool resumed = false;
        QString kind = QStringLiteral("length_mismatch");
        int observedSync = -1;
    };
    QVector<Fault> faults; // First 10000 regions; aggregate counters cover all regions.
    quint64 skippedRegions = 0;
    quint64 skippedBytes = 0;
    quint64 ambiguousRecords = 0;
    quint64 recordCount = 0;
    quint64 routedRecordCount = 0;
    quint64 metadataRecordCount = 0;
    quint64 terminalMarkerBytes = 0;
    quint64 trailingFillBytes = 0;
    quint64 discardedTailRecords = 0;
    quint64 discardedTailBytes = 0; // Entire incomplete record and its FF tail.
    qint64 discardedTailOffset = -1;
};

struct VmcLogInspection {
    MixedWireFormat wireFormat = MixedWireFormat::HaVmc;
    qint64 sourceBytes = 0;
    int descriptorCount = 0;
    int fieldCount = 0;
    int activeStreamCount = 0;
    quint64 estimatedConvertedDataBytes = 0;
    VmcReadSummary summary;
};

class VmcLogReader {
public:
    using RecordVisitor = std::function<bool(const VmcRecord&, const VmcStreamDescriptor*)>;
    using CancelCheck = std::function<bool()>;

    bool ReadHeader(const QString& path, VmcSourceHeader& outHeader,
                    QString& errorMessage) const;
    bool VisitRecords(const QString& path, const VmcSourceHeader& header,
                      const RecordVisitor& visitor, VmcReadSummary& outSummary,
                      QString& errorMessage, const CancelCheck& isCancelled = {}) const;
    bool Inspect(const QString& path, VmcLogInspection& outInspection,
                 QString& errorMessage, const CancelCheck& isCancelled = {}) const;
};

}  // namespace pat
