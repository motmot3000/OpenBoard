/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard.
 *
 * OpenBoard is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 3 of the License,
 * with a specific linking exception for the OpenSSL project's
 * "OpenSSL" library (or with modified versions of it that use the
 * same license as the "OpenSSL" library).
 *
 * OpenBoard is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with OpenBoard. If not, see <http://www.gnu.org/licenses/>.
 */

#include "UBApplicationProfile.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QSettings>

namespace
{
    const QString lockName = QStringLiteral(".openboard-api-profile.lock");

    void removeAbandonedProfiles(const QString& currentPath)
    {
        const QDir temporary(QDir::tempPath());
        const auto owner = QFileInfo(currentPath).ownerId();
        const auto profiles = temporary.entryInfoList({"OpenBoard-api-??????"}, QDir::Dirs | QDir::NoSymLinks);
        for (const auto& profile : profiles)
        {
            if (profile.absoluteFilePath() == currentPath || profile.ownerId() != owner)
            {
                continue;
            }
            QDir directory(profile.absoluteFilePath());
            const QFileInfo marker(directory.filePath(lockName));
            if (!marker.isFile() || marker.isSymLink() || marker.ownerId() != profile.ownerId())
            {
                continue;
            }
            // Never reclaim a live profile on the basis of its age, or an unmarked directory.
            QLockFile lock(marker.absoluteFilePath());
            lock.setStaleLockTime(0);
            qint64 pid = 0;
            QString host, application;
            if (lock.getLockInfo(&pid, &host, &application) && pid > 0 && lock.tryLock(0))
            {
                lock.unlock();
                directory.removeRecursively();
            }
        }
    }
}

const UBApplicationProfile* UBApplicationProfile::sCurrent = nullptr;

UBApplicationProfile::UBApplicationProfile()
    : mDirectory(QDir::tempPath() + "/OpenBoard-api-XXXXXX")
    , mLifetimeLock(mDirectory.filePath(lockName))
{
}

std::unique_ptr<UBApplicationProfile> UBApplicationProfile::createTemporary(QString* error)
{
    if (sCurrent || QCoreApplication::instance())
    {
        if (error)
        {
            *error = "The isolated profile must be created before the application.";
        }
        return nullptr;
    }

    auto profile = std::unique_ptr<UBApplicationProfile>(new UBApplicationProfile);
    if (!profile->mDirectory.isValid())
    {
        if (error)
        {
            *error = profile->mDirectory.errorString();
        }
        return nullptr;
    }

    if (!profile->mLifetimeLock.tryLock(0))
    {
        if (error)
        {
            *error = "Cannot lock the isolated profile.";
        }
        return nullptr;
    }
    removeAbandonedProfiles(profile->rootPath());

    const QStringList directories{"data", "images", "videos", "audio", "recordings",
                                  "imports", "exports", "temporary", "interactive content", "interactive favorites"};
    for (const QString& directory : directories)
    {
        if (!QDir().mkpath(profile->path(directory)))
        {
            if (error)
            {
                *error = "Cannot create profile directory: " + directory;
            }
            return nullptr;
        }
    }

    sCurrent = profile.get();
    return profile;
}

UBApplicationProfile::~UBApplicationProfile()
{
    if (sCurrent == this)
    {
        sCurrent = nullptr;
    }
}

const UBApplicationProfile* UBApplicationProfile::current()
{
    return sCurrent;
}

QString UBApplicationProfile::rootPath() const
{
    return mDirectory.path();
}

QString UBApplicationProfile::path(const QString& relativePath) const
{
    return QDir(rootPath()).filePath(relativePath);
}

QString UBApplicationProfile::prepareSettings(const QString& defaultsFile, QString* error) const
{
    const QString settingsFile = path("OpenBoard.config");
    if (!mSettingsFile.isEmpty())
    {
        return mSettingsFile;
    }

    QFile defaults(defaultsFile);
    if (!defaults.copy(settingsFile))
    {
        if (error)
        {
            *error = "Cannot copy application defaults: " + defaults.errorString();
        }
        return {};
    }
    if (!QFile::setPermissions(settingsFile, QFileDevice::ReadOwner | QFileDevice::WriteOwner))
    {
        if (error)
        {
            *error = "Cannot make the isolated settings file writable.";
        }
        QFile::remove(settingsFile);
        return {};
    }

    QSettings::Status status;
    {
        QSettings settings(settingsFile, QSettings::IniFormat);
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        settings.setIniCodec("utf-8");
#endif
        settings.setValue("App/DataDirectory", path("data"));
        settings.setValue("App/UserImageDirectory", path("images"));
        settings.setValue("App/UserVideoDirectory", path("videos"));
        settings.setValue("App/UserAudioDirectory", path("audio"));
        settings.setValue("App/UserInteractiveContentDirectory", path("interactive content"));
        settings.setValue("App/UserInteractiveFavoritesDirectory", path("interactive favorites"));
        settings.setValue("Podcast/RecordingDirectory", path("recordings"));
        settings.setValue("App/RunInWindow", true);
        settings.setValue("App/UseMultiscreenMode", false);
        settings.setValue("App/EnableStartupHints", false);
        settings.setValue("App/EnableAutomaticSoftwareUpdates", false);
        settings.setValue("App/IsInSoftwareUpdateProcess", false);
        settings.setValue("App/StartMode", 0);
        settings.setValue("App/LastSessionDocumentUUID", QString());
        settings.setValue("App/LastSessionPageIndex", 0);
        settings.setValue("Web/PrivateBrowsing", true);
        settings.setValue("Web/Homepage", "about:blank");

        const QStringList importKeys{"Import/LastImportFilePath", "Import/LastImportFolderPath",
                                     "Library/LastImportToLibraryPath", "Library/LastPicturePath",
                                     "Library/LastWidgetPath", "Library/LastVideoPath"};
        for (const QString& key : importKeys)
        {
            settings.setValue(key, path("imports"));
        }
        settings.setValue("Export/LastExportFilePath", path("exports"));
        settings.setValue("Export/LastExportDirPath", path("exports"));
        settings.sync();
        status = settings.status();
    }
    if (status != QSettings::NoError)
    {
        if (error)
        {
            *error = "Cannot initialize isolated application settings.";
        }
        QFile::remove(settingsFile);
        return {};
    }

    mSettingsFile = settingsFile;
    return settingsFile;
}
