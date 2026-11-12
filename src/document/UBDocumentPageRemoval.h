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

#include <QSet>
#include <QStringList>
#include <memory>
#include <optional>

class QTemporaryDir;

// Moves original page files aside until the caller commits the document TOC.
class UBDocumentPageRemoval final
{
public:
    static std::unique_ptr<UBDocumentPageRemoval> prepare(const QString& documentPath,
                                                         const QStringList& filenames, QString* error = nullptr);
    static bool recover(const QString& documentPath, const std::optional<QSet<QString>>& referencedFiles,
                        QString* error = nullptr);
    ~UBDocumentPageRemoval();

    UBDocumentPageRemoval(const UBDocumentPageRemoval&) = delete;
    UBDocumentPageRemoval& operator=(const UBDocumentPageRemoval&) = delete;

    bool rollback();
    void commit();

private:
    explicit UBDocumentPageRemoval(const QString& documentPath);
    QString mDocumentPath;
    std::unique_ptr<QTemporaryDir> mDirectory;
    QStringList mMovedFiles;
    bool mFinished = false;
};
