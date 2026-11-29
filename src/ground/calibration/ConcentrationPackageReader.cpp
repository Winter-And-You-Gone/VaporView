#include "ConcentrationPackageReader.h"

#include <QJsonDocument>

namespace VaporView::Ground::Calibration {
namespace {
bool whitespace(int c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }
}

int ConcentrationPackageReader::peek()
{
    if (pos_ == buffer_.size()) {
        buffer_ = file_.read(64 * 1024);
        pos_ = 0;
        if (buffer_.isEmpty()) return -1;
    }
    return static_cast<unsigned char>(buffer_[pos_]);
}

int ConcentrationPackageReader::nextToken()
{
    int c;
    while (whitespace(c = peek())) ++pos_;
    return c;
}

bool ConcentrationPackageReader::take(char c)
{
    if (nextToken() != c) return false;
    ++pos_;
    return true;
}

// Split at JSON value boundaries. Qt parses the actual keys, metadata and rows.
// Append contiguous spans so single-line compact exports use the same bounded
// input buffer as indented files. A null destination skips the entire value.
bool ConcentrationPackageReader::value(QByteArray* bytes)
{
    const int first = nextToken();
    if (first < 0) return false;
    const bool primitive = first != '{' && first != '[' && first != '"';
    int depth = 0;
    bool quoted = false, escaped = false, consumed = false;
    while (peek() >= 0) {
        const auto start = pos_;
        while (pos_ < buffer_.size()) {
            const char c = buffer_[pos_];
            if (primitive && (whitespace(c) || c == ',' || c == '}' || c == ']')) {
                if (bytes) bytes->append(buffer_.constData() + start, pos_ - start);
                return consumed;
            }
            ++pos_;
            consumed = true;
            if (quoted) {
                if (escaped) escaped = false;
                else if (c == '\\') escaped = true;
                else if (c == '"') quoted = false;
            } else if (c == '"') quoted = true;
            else if (c == '{' || c == '[') ++depth;
            else if (c == '}' || c == ']') --depth;
            if (!primitive && !quoted && depth == 0) {
                if (bytes) bytes->append(buffer_.constData() + start, pos_ - start);
                return true;
            }
        }
        if (bytes) bytes->append(buffer_.constData() + start, pos_ - start);
    }
    return false;
}

bool ConcentrationPackageReader::readKey(QString& key)
{
    QByteArray bytes;
    if (nextToken() != '"' || !value(&bytes) || !take(':')) return false;
    const auto parsed = QJsonValue::fromJson(bytes);
    if (!parsed.isString()) return false;
    key = parsed.toString();
    return true;
}

bool ConcentrationPackageReader::readRow(QJsonObject& row)
{
    QByteArray bytes;
    if (nextToken() != '{' || !value(&bytes)) return false;
    const auto parsed = QJsonDocument::fromJson(bytes);
    if (!parsed.isObject()) return false;
    row = parsed.object();
    return true;
}

bool ConcentrationPackageReader::readPrefix(qsizetype limit, QJsonArray& rows, QString& kind, bool& atEnd, QJsonObject* snapshot)
{
    if (file_.peek(3) == QByteArray::fromHex("efbbbf")) file_.read(3);
    if (!take('{')) return false;
    atEnd = false;
    do {
        QString key;
        if (!readKey(key)) return false;
        if (key == "results") {
            if (atEnd || !take('[')) return false;
            atEnd = take(']');
            while (!atEnd && rows.size() < limit) {
                QJsonObject row;
                if (!readRow(row)) return false;
                rows.append(row);
                atEnd = take(']');
                if (!atEnd && !take(',')) return false;
            }
            if (!atEnd || (!snapshot && !kind.isEmpty())) return true;
        } else if (key == "kind" || key == "schema_version" || (snapshot && key == "snapshot")) {
            QByteArray bytes;
            if (!value(&bytes)) return false;
            const auto field = QJsonValue::fromJson(bytes);
            if (key == "kind") {
                kind = field.toString();
                if (kind != "recorded_water_concentrations" || (!snapshot && atEnd)) return true;
            } else if (key == "snapshot") *snapshot = field.toObject();
            else if (field != 1 && !kind.isEmpty()) return false;
        } else if (!value(nullptr)) return false;
    } while (take(','));
    return atEnd && take('}') && nextToken() == -1 && file_.error() == QFileDevice::NoError;
}
}
