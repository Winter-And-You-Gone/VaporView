#pragma once
#include "FpgaWaveformAssembler.h"
#include <QFile>
#include <QHash>
#include <QJsonObject>

namespace VaporView::Session
{
// Each frame is a little-endian metadata length, UTF-8 JSON and lossless ADC or DLIA payload.
// References carry a digest of the entire frame and are portable between hosts.
class CalibrationWaves
{
  public:
    bool open(const QString& directory, const QString& run, QString& error);
    QJsonObject append(quint64 host, const FpgaWave::CompletedStream& stream, QString& error);
    bool appendAdc(quint64 host, const FpgaWave::CompletedStream& stream, QString& error);
    struct Frame {
        QString filename;
        qint64 offset = 0, payload = 0, end = 0;
        quint64 host = 0;
        quint32 cycle = 0;
        int source = 0, format = -1;
    };
    struct Index {
        QVector<Frame> adc, dlia;
        QHash<quint64,int> byChannelCycle;
        const Frame* lookup(int source, quint32 cycle) const;
        bool valid = false;
    };
    static Index scan(const QString& filename);
    static bool readAdc(const Frame& frame, QVector<double>& values);
    static bool readDlia(const Frame& frame, FpgaWave::CompletedStream& stream);
    // Reads a page of original sample positions from a validated evidence file.
    static QJsonObject samplePage(const QString& filename, int frame, int first, QString component, qint64 targetCycle = -1, int stride = 1);
    static bool read(const QString& directory, const QJsonObject& reference, quint64 host,
                     FpgaWave::CompletedStream& stream, QString& error);
    void close()
    {
        file_.close();
    }

  private:
    QFile file_;
    QString run_;
};
} // namespace VaporView::Session
