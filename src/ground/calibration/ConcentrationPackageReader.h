#pragma once

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonObject>

namespace VaporView::Ground::Calibration {

// Locate results without materializing the array. Both v1 writers put the
// snapshot after the results, and JSON object members may appear in any order.
class ConcentrationPackageReader {
public:
    explicit ConcentrationPackageReader(QFile& file) : file_(file) {}
    bool readPrefix(qsizetype limit, QJsonArray& rows, QString& kind, bool& atEnd, QJsonObject* snapshot);

private:
    bool readKey(QString& key);
    bool readRow(QJsonObject& row);
    int peek();
    int nextToken();
    bool take(char c);
    bool value(QByteArray* bytes);

    QFile& file_;
    QByteArray buffer_;
    qsizetype pos_ = 0;
};
}
