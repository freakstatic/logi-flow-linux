#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QString>

#include <memory>
#include <utility>

namespace logi::flow::ui {

class PortalPermissionStore {
public:
    explicit PortalPermissionStore(QString scope) : _scope(std::move(scope)) {}

    bool take(QString* token) {
        const auto config = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
        if (config.isEmpty() || _scope.isEmpty())
            return false;
        const auto directory = config + QStringLiteral("/LogiOptionsLinux/") + _scope;
        if (QFileInfo(directory).isSymLink() || !QDir().mkpath(directory) ||
            !QFile::setPermissions(directory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
            return false;
        _path = directory + QStringLiteral("/restore.json");
        _lock = std::make_unique<QLockFile>(directory + QStringLiteral("/restore.lock"));
        _lock->setStaleLockTime(0);
        if (!_lock->tryLock(0))
            return false;
        QFile file(_path);
        if (!file.exists())
            return true;
        if (QFileInfo(file).isSymLink() || !file.open(QIODevice::ReadOnly) || file.size() > 16384)
            return false;
        const auto document = QJsonDocument::fromJson(file.readAll());
        file.close();
        const auto row = document.object();
        const auto value = row.value("restore_token");
        if (row.value("version").toInt() == 1 && value.isString() && valid(value.toString()))
            *token = value.toString();

        return QFile::remove(_path);
    }

    bool replace(const QString& token) {
        if (!_lock || !_lock->isLocked())
            return false;
        if (!token.isEmpty()) {
            QSaveFile file(_path);
            const auto bytes =
                QJsonDocument(QJsonObject{{"version", 1}, {"restore_token", token}}).toJson(QJsonDocument::Compact);
            if (!file.open(QIODevice::WriteOnly) || !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner) ||
                file.write(bytes) != bytes.size() || !file.commit())
                return false;
        }
        _lock.reset();
        return true;
    }

    void release() { _lock.reset(); }

    static bool valid(const QString& token) { return !token.isEmpty() && token.toUtf8().size() <= 4096; }

private:
    QString _scope;
    QString _path;
    std::unique_ptr<QLockFile> _lock;
};

}
