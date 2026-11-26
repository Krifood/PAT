#pragma once

#include "core/IndexedMixedReader.h"
#include <QStringList>

class QIODevice;

namespace pat {

// The producer supplies samples in time order within each column (zero-based).
using PlotSampleProducer = std::function<bool(const IndexedMixedReader::SampleSink&, QString&)>;

bool WritePlotCsv(QIODevice& output, const QStringList& names, const QString& timeUnit,
                  bool compareRawTimestamps, const PlotSampleProducer& produce,
                  quint64& rows, QString& error, const std::function<bool()>& cancelled = {},
                  const QStringList& groupKeys = {}, const QStringList& groupNames = {});

}  // namespace pat
