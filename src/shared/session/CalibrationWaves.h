#pragma once
#include "FpgaWaveformAssembler.h"
#include <QFile>
#include <QJsonObject>

namespace VaporView::Session
{
// Each frame is a little-endian metadata length, UTF-8 JSON and lossless DLIA words.
// References carry a digest of the entire frame and are portable between hosts.
class CalibrationWaves
{
  public:
    bool open(const QString& directory, const QString& run, QString& error);
    QJsonObject append(quint64 host, const FpgaWave::CompletedStream& stream, QString& error);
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
