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

#include "UBDocumentPageRemoval.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTemporaryDir>

namespace
{
const QString journalFilename = QStringLiteral("transaction.json");
const QString directoryPattern = QStringLiteral(".page-removal-*");

bool validFilename(const QString& filename)
{
    static const QRegularExpression pattern(QStringLiteral("\\Apage[0-9]+\\.(svg|thumbnail\\.jpg)\\z"));
    return pattern.match(filename).hasMatch();
}

bool reject(QString* error, const QString& message)
{
    if (error)
        *error = message;
    return false;
}
}

UBDocumentPageRemoval::UBDocumentPageRemoval(const QString& documentPath)
    : mDocumentPath(documentPath)
    , mDirectory(std::make_unique<QTemporaryDir>(documentPath + "/.page-removal-XXXXXX"))
{
    // Failed recovery must leave the only remaining copy available on disk.
    mDirectory->setAutoRemove(false);
}

std::unique_ptr<UBDocumentPageRemoval> UBDocumentPageRemoval::prepare(const QString& documentPath,
                                                                    const QStringList& filenames, QString* error)
{
    if (filenames.isEmpty() || !QFileInfo(documentPath).isDir() || QFileInfo(documentPath).isSymLink())
    {
        reject(error, "The page removal source is invalid.");
        return {};
    }
    QSet<QString> uniqueNames;
    for (const auto& name : filenames)
    {
        const QFileInfo source(QDir(documentPath).filePath(name));
        if (!validFilename(name) || uniqueNames.contains(name) || !source.isFile() || source.isSymLink())
        {
            reject(error, "A page removal file is invalid, missing, or duplicated.");
            return {};
        }
        uniqueNames.insert(name);
    }

    auto removal = std::unique_ptr<UBDocumentPageRemoval>(new UBDocumentPageRemoval(documentPath));
    if (!removal->mDirectory->isValid())
    {
        reject(error, "The page recovery directory could not be created.");
        return {};
    }
    const QByteArray content = QJsonDocument(QJsonObject{{"version", 1},
                                                         {"files", QJsonArray::fromStringList(filenames)}}).toJson();
    QSaveFile journal(removal->mDirectory->filePath(journalFilename));
    if (!journal.open(QIODevice::WriteOnly) || journal.write(content) != content.size() || !journal.commit())
    {
        reject(error, "The page recovery journal could not be committed.");
        return {};
    }
    for (const auto& name : filenames)
    {
        if (!QFile::rename(QDir(documentPath).filePath(name), removal->mDirectory->filePath(name)))
        {
            reject(error, "A page file could not be staged for removal.");
            return {};
        }
        removal->mMovedFiles.append(name);
    }
    return removal;
}

UBDocumentPageRemoval::~UBDocumentPageRemoval()
{
    if (!mFinished)
        rollback();
}

bool UBDocumentPageRemoval::rollback()
{
    if (mFinished || !mDirectory->isValid())
        return true;
    bool restored = true;
    for (int index = mMovedFiles.size() - 1; index >= 0; --index)
    {
        const QString name = mMovedFiles.at(index);
        if (QFile::rename(mDirectory->filePath(name), QDir(mDocumentPath).filePath(name)))
            mMovedFiles.removeAt(index);
        else
            restored = false;
    }
    if (!restored)
    {
        qCritical() << "Page recovery files were retained in" << mDirectory->path();
        return false;
    }
    mFinished = mDirectory->remove();
    return mFinished;
}

void UBDocumentPageRemoval::commit()
{
    mFinished = true;
    if (!mDirectory->remove())
        qWarning() << "Committed page removal will be cleaned up on the next load:" << mDirectory->path();
}

bool UBDocumentPageRemoval::recover(const QString& documentPath,
                                  const std::optional<QSet<QString>>& referencedFiles, QString* error)
{
    const QDir document(documentPath);
    const auto directories = document.entryInfoList({directoryPattern}, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
    for (const auto& info : directories)
    {
        if (info.isSymLink())
            return reject(error, "A page recovery directory is a symbolic link.");
        const QDir directory(info.absoluteFilePath());
        const auto entries = directory.entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
        if (entries.isEmpty())
        {
            if (!document.rmdir(info.fileName()))
                return reject(error, "An empty page recovery directory could not be removed.");
            continue;
        }
        QFile journal(directory.filePath(journalFilename));
        if (QFileInfo(journal).isSymLink() || !journal.open(QIODevice::ReadOnly) || journal.size() > 1024 * 1024)
            return reject(error, "A page recovery journal could not be read.");
        const auto data = journal.readAll();
        if (journal.error() != QFileDevice::NoError)
            return reject(error, "A page recovery journal could not be read completely.");
        journal.close();
        QJsonParseError parseError;
        const auto json = QJsonDocument::fromJson(data, &parseError);
        const auto object = json.object();
        if (parseError.error != QJsonParseError::NoError || !json.isObject() || object.value("version") != 1 ||
            !object.value("files").isArray() || object.value("files").toArray().isEmpty())
            return reject(error, "A page recovery journal is invalid.");
        QSet<QString> filenames;
        for (const auto& value : object.value("files").toArray())
        {
            const QString filename = value.toString();
            if (!value.isString() || !validFilename(filename) || filenames.contains(filename))
                return reject(error, "A page recovery journal contains an invalid file reference.");
            filenames.insert(filename);
        }
        for (const auto& entry : entries)
        {
            const QFileInfo file(directory.filePath(entry));
            if (file.isSymLink() || !file.isFile() || (entry != journalFilename && !filenames.contains(entry)))
                return reject(error, "A page recovery directory contains an unexpected entry.");
        }
        for (const auto& name : filenames)
        {
            const QString source = directory.filePath(name);
            const QString destination = document.filePath(name);
            if (!referencedFiles || referencedFiles->contains(name))
            {
                if (QFileInfo::exists(source))
                {
                    if (QFileInfo::exists(destination) || QFileInfo(destination).isSymLink() || !QFile::rename(source, destination))
                        return reject(error, "A referenced page file could not be recovered without overwriting another file.");
                }
                else if (!QFileInfo(destination).isFile() || QFileInfo(destination).isSymLink())
                {
                    return reject(error, "A referenced page file is missing from its recovery directory.");
                }
            }
            else if (QFileInfo::exists(source) && !QFile::remove(source))
            {
                return reject(error, "An unreferenced page recovery file could not be removed.");
            }
        }
        if (!QFile::remove(directory.filePath(journalFilename)) || !document.rmdir(info.fileName()))
            return reject(error, "A completed page recovery journal could not be removed.");
    }
    return true;
}
