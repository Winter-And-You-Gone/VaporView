#pragma once

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <functional>

namespace VaporView::Ground::Calibration {

// Locate results without materializing the array. Both v1 writers put the
// snapshot after the results, and JSON object members may appear in any order.
class ConcentrationPackageReader {
public:
    explicit ConcentrationPackageReader(QFile& file) : file_(file) {}
    QJsonArray readPreview(qsizetype limit);
    bool readEnvelope(QJsonObject& envelope);
    bool readRows(const std::function<bool(const QJsonObject&)>& visitor);

private:
    bool readKey(QString& key);
    bool readRow(QJsonObject& row);
    int peek();
    int nextToken();
    bool take(char c);
    bool value(QByteArray* bytes);
    qint64 position() const { return file_.pos() - (buffer_.size() - pos_); }

    QFile& file_;
    QByteArray buffer_;
    qsizetype pos_ = 0;
    qint64 arrayOffset_ = -1;
};
}
