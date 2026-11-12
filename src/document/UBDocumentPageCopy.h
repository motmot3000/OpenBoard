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

#pragma once

#include <QByteArray>
#include <QHash>
#include <QStringList>
#include <QUuid>
#include <memory>

// Owns unpublished files until the caller has committed the destination TOC.
class UBDocumentPageCopy final
{
public:
    struct Files
    {
        QString scene;
        QString thumbnail;
    };

    static std::unique_ptr<UBDocumentPageCopy> prepare(const Files& source, const Files& destination,
                                                       const QStringList& assets, const QString& documentNamespace,
                                                       QString* error = nullptr);
    ~UBDocumentPageCopy();

    UBDocumentPageCopy(const UBDocumentPageCopy&) = delete;
    UBDocumentPageCopy& operator=(const UBDocumentPageCopy&) = delete;

    QUuid pageUuid() const { return mPageUuid; }
    const QHash<QUuid, QUuid>& objectIds() const { return mObjectIds; }
    const QStringList& assets() const { return mAssets; }
    void commit() { mCommitted = true; }

private:
    UBDocumentPageCopy() = default;
    bool rewriteScene(const QByteArray& source, const QString& documentNamespace, QByteArray& destination);
    bool copyAsset(const QString& source, const QString& destination, int depth = 0);
    bool createDirectory(const QString& path);
    bool writeNewFile(const QString& path, const QByteArray& content);
    bool reject(const QString& error);

    QUuid mPageUuid = QUuid::createUuid();
    QHash<QUuid, QUuid> mObjectIds;
    QHash<QString, QString> mSnapshotPaths;
    QStringList mAssets;
    QStringList mCreatedFiles;
    QStringList mCreatedDirectories;
    QString mError;
    bool mCommitted = false;
};
