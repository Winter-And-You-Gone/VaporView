#pragma once

#include "RecordingOrigin.h"
#include <QLockFile>
#include <memory>

namespace VaporView::Session
{
// The marker locates an interrupted recording. Only a live recorder holds its owner lock.
class SessionRecovery
{
public:
    static QString recover(const QString& marker, RecordingOrigin origin);
    QString begin(const QString& marker, RecordingOrigin origin, const QString& directory);
    void finish();

private:
    QString marker_;
    std::unique_ptr<QLockFile> owner_;
};
}
