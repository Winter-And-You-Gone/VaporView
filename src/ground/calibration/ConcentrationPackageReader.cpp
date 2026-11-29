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

bool ConcentrationPackageReader::readEnvelope(QJsonObject& envelope)
{
    if (file_.peek(3) == QByteArray::fromHex("efbbbf")) file_.read(3);
    if (!take('{')) return false;
    do {
        QByteArray keyBytes;
        if (nextToken() != '"' || !value(&keyBytes) || !take(':')) return false;
        const auto keyValue = QJsonValue::fromJson(keyBytes);
        if (!keyValue.isString() || envelope.contains(keyValue.toString())) return false;
        const auto key = keyValue.toString();
        if (key == "results") {
            if (nextToken() != '[') return false;
            arrayOffset_ = position();
            if (!value(nullptr)) return false;
            envelope.insert(key, QJsonArray{});
        } else {
            QByteArray bytes;
            if (!value(&bytes)) return false;
            QJsonParseError error;
            const auto parsed = QJsonValue::fromJson(bytes, &error);
            if (error.error != QJsonParseError::NoError) return false;
            envelope.insert(key, parsed);
        }
    } while (take(','));
    return take('}') && nextToken() == -1 && file_.error() == QFileDevice::NoError && arrayOffset_ >= 0;
}

bool ConcentrationPackageReader::readRows(const std::function<bool(const QJsonObject&)>& visitor)
{
    if (!file_.seek(arrayOffset_)) return false;
    buffer_.clear();
    pos_ = 0;
    if (!take('[')) return false;
    if (take(']')) return true;
    do {
        QByteArray bytes;
        if (nextToken() != '{' || !value(&bytes)) return false;
        const auto row = QJsonDocument::fromJson(bytes);
        if (!row.isObject() || !visitor(row.object())) return false;
    } while (take(','));
    return take(']') && file_.error() == QFileDevice::NoError;
}
}
