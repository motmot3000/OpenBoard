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

#include "UBDocumentPageCopy.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

namespace
{
bool isRelativeAssetPath(const QString& path)
{
    return !path.isEmpty() && !QDir::isAbsolutePath(path) && path != QStringLiteral(".") &&
           path != QStringLiteral("..") && !path.startsWith(QStringLiteral("../"));
}

bool sameContents(const QString& first, const QString& second)
{
    QFile a(first);
    QFile b(second);
    if (!a.open(QIODevice::ReadOnly) || !b.open(QIODevice::ReadOnly) || a.size() != b.size())
        return false;
    while (!a.atEnd())
    {
        const auto block = a.read(64 * 1024);
        if (block.isEmpty() || block != b.read(block.size()))
            return false;
    }
    return a.error() == QFile::NoError && b.error() == QFile::NoError;
}
}

std::unique_ptr<UBDocumentPageCopy> UBDocumentPageCopy::prepare(const Files& source, const Files& destination,
                                                              const QStringList& assets,
                                                              const QString& documentNamespace, QString* error)
{
    auto copy = std::unique_ptr<UBDocumentPageCopy>(new UBDocumentPageCopy);
    const auto failed = [&]() -> std::unique_ptr<UBDocumentPageCopy>
    {
        if (error)
            *error = copy->mError;
        return nullptr;
    };

    QFile input(source.scene);
    QByteArray xml;
    if (!input.open(QIODevice::ReadOnly))
    {
        copy->reject(QStringLiteral("Cannot read the source page: %1").arg(input.errorString()));
        return failed();
    }
    const auto original = input.readAll();
    if (input.error() != QFile::NoError || !copy->rewriteScene(original, documentNamespace, xml))
    {
        if (copy->mError.isEmpty())
            copy->reject(QStringLiteral("Cannot read the complete source page."));
        return failed();
    }

    const QDir sourceDirectory(QFileInfo(source.scene).absolutePath());
    const QDir targetDirectory(QFileInfo(destination.scene).absolutePath());
    for (const auto& asset : assets)
    {
        const auto relative = QDir::cleanPath(asset);
        if (!isRelativeAssetPath(relative))
        {
            copy->reject(QStringLiteral("Invalid document asset path: %1").arg(asset));
            return failed();
        }
        const auto target = copy->mSnapshotPaths.value(relative, relative);
        // Widget snapshots are a cache; the widget package itself is required.
        if (copy->mSnapshotPaths.contains(relative) && !QFileInfo::exists(sourceDirectory.filePath(relative)))
            continue;
        if (!copy->copyAsset(sourceDirectory.filePath(relative), targetDirectory.filePath(target)))
            return failed();
        copy->mAssets.append(target);
    }
    for (auto it = copy->mSnapshotPaths.cbegin(); it != copy->mSnapshotPaths.cend(); ++it)
    {
        if (!copy->mAssets.contains(it.value()) && QFileInfo::exists(sourceDirectory.filePath(it.key())))
        {
            if (!copy->copyAsset(sourceDirectory.filePath(it.key()), targetDirectory.filePath(it.value())))
                return failed();
            copy->mAssets.append(it.value());
        }
    }
    if (!source.thumbnail.isEmpty() && QFileInfo::exists(source.thumbnail) &&
        !copy->copyAsset(source.thumbnail, destination.thumbnail))
        return failed();
    if (!copy->writeNewFile(destination.scene, xml))
        return failed();
    copy->mAssets.removeDuplicates();
    copy->mAssets.sort();
    if (error)
        error->clear();
    return copy;
}

UBDocumentPageCopy::~UBDocumentPageCopy()
{
    if (mCommitted)
        return;
    for (auto it = mCreatedFiles.crbegin(); it != mCreatedFiles.crend(); ++it)
    {
        if (!QFile::remove(*it))
            qWarning() << "Cannot remove an unpublished page-copy file:" << *it;
    }
    for (auto it = mCreatedDirectories.crbegin(); it != mCreatedDirectories.crend(); ++it)
    {
        if (!QDir().rmdir(*it))
            qWarning() << "Cannot remove an unpublished page-copy directory:" << *it;
    }
}

bool UBDocumentPageCopy::rewriteScene(const QByteArray& source, const QString& documentNamespace,
                                     QByteArray& destination)
{
    if (documentNamespace.isEmpty())
        return reject(QStringLiteral("The document namespace is missing."));
    QXmlStreamReader reader(source);
    QUuid sourcePage;
    int depth = 0;
    int groupsDepth = 0;
    while (!reader.atEnd())
    {
        reader.readNext();
        if (reader.isEndElement())
        {
            if (groupsDepth == depth)
                groupsDepth = 0;
            --depth;
            continue;
        }
        if (!reader.isStartElement())
            continue;
        ++depth;
        const auto attributes = reader.attributes();
        if (depth == 1)
        {
            sourcePage = QUuid(attributes.value(documentNamespace, QStringLiteral("uuid")).toString());
            if (reader.name() != QLatin1String("svg") || sourcePage.isNull())
                return reject(QStringLiteral("The source is not an identified OpenBoard page."));
        }
        if (depth == 2 && reader.name() == QLatin1String("groups"))
            groupsDepth = depth;
        const auto registerIdentity = [&](const QString& value)
        {
            const QUuid identity(value);
            if (identity.isNull() || identity == sourcePage)
                return false;
            if (!mObjectIds.contains(identity))
                mObjectIds.insert(identity, QUuid::createUuid());
            return true;
        };
        if (depth > 1)
        {
            for (const auto& attribute : attributes)
            {
                if (attribute.namespaceUri() == documentNamespace &&
                    (attribute.name() == QLatin1String("uuid") || attribute.name() == QLatin1String("stroke-uuid")) &&
                    !registerIdentity(attribute.value().toString()))
                    return reject(QStringLiteral("The page contains an invalid object identity."));
            }
        }
        if (groupsDepth && reader.name() == QLatin1String("group") &&
            !registerIdentity(attributes.value(QStringLiteral("id")).toString()))
            return reject(QStringLiteral("The page contains an invalid selection-group identity."));

        if (reader.name() == QLatin1String("foreignObject") &&
            attributes.hasAttribute(documentNamespace, QStringLiteral("src")))
        {
            const auto oldId = attributes.value(documentNamespace, QStringLiteral("uuid")).toString();
            if (!mObjectIds.contains(QUuid(oldId)))
                return reject(QStringLiteral("The widget instance has no identity."));
            mSnapshotPaths.insert(QStringLiteral("widgets/%1.png").arg(oldId),
                                  QStringLiteral("widgets/%1.png").arg(mObjectIds.value(QUuid(oldId)).toString()));
        }
    }
    if (reader.hasError() || sourcePage.isNull())
        return reject(QStringLiteral("Cannot parse the source page: %1").arg(reader.errorString()));

    // A token-level rewrite preserves rich-text whitespace and unrelated UUID-valued data.
    QXmlStreamReader input(source);
    QXmlStreamWriter output(&destination);
    depth = 0;
    groupsDepth = 0;
    while (!input.atEnd())
    {
        input.readNext();
        if (input.isStartElement())
        {
            ++depth;
            if (depth == 2 && input.name() == QLatin1String("groups"))
                groupsDepth = depth;
            output.writeStartElement(input.qualifiedName().toString());
            for (const auto& declaration : input.namespaceDeclarations())
                output.writeNamespace(declaration.namespaceUri().toString(), declaration.prefix().toString());
            for (const auto& attribute : input.attributes())
            {
                QString value = attribute.value().toString();
                const bool instanceAttribute = attribute.namespaceUri() == documentNamespace &&
                    (attribute.name() == QLatin1String("uuid") || attribute.name() == QLatin1String("parent") ||
                     attribute.name() == QLatin1String("stroke-uuid"));
                const bool groupAttribute = groupsDepth && attribute.namespaceUri().isEmpty() &&
                    attribute.name() == QLatin1String("id") &&
                    (input.name() == QLatin1String("group") || input.name() == QLatin1String("element"));
                if (instanceAttribute || groupAttribute)
                {
                    const QUuid oldId(value);
                    if (depth == 1 && attribute.name() == QLatin1String("uuid"))
                        value = mPageUuid.toString();
                    else if (mObjectIds.contains(oldId))
                        value = mObjectIds.value(oldId).toString();
                    else if (!oldId.isNull() || groupAttribute)
                        return reject(QStringLiteral("The page contains an unresolved object reference."));
                }
                output.writeAttribute(attribute.qualifiedName().toString(), value);
            }
        }
        else
        {
            output.writeCurrentToken(input);
            if (input.isEndElement())
            {
                if (groupsDepth == depth)
                    groupsDepth = 0;
                --depth;
            }
        }
    }
    return (!input.hasError() && !output.hasError()) ||
           reject(QStringLiteral("Cannot serialize the copied page."));
}

bool UBDocumentPageCopy::createDirectory(const QString& path)
{
    const QFileInfo info(path);
    if (info.isSymLink())
        return reject(QStringLiteral("A document asset directory is a symbolic link: %1").arg(path));
    if (info.exists())
        return info.isDir() || reject(QStringLiteral("An asset directory is occupied by a file: %1").arg(path));
    const auto parent = info.absolutePath();
    if (parent == path || !createDirectory(parent) || !QDir().mkdir(path))
        return reject(QStringLiteral("Cannot create an asset directory: %1").arg(path));
    mCreatedDirectories.append(path);
    return true;
}

bool UBDocumentPageCopy::copyAsset(const QString& source, const QString& destination, int depth)
{
    const QFileInfo from(source);
    const QFileInfo to(destination);
    if (depth > 64 || from.isSymLink() || to.isSymLink() || !from.exists())
        return reject(QStringLiteral("Cannot copy the document asset: %1").arg(source));
    if (from.canonicalFilePath() == to.canonicalFilePath())
        return true;
    if (from.isDir())
    {
        if (!createDirectory(destination))
            return false;
        const auto entries = QDir(source).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const auto& entry : entries)
        {
            if (!copyAsset(entry.absoluteFilePath(), QDir(destination).filePath(entry.fileName()), depth + 1))
                return false;
        }
        return true;
    }
    if (!from.isFile() || !createDirectory(to.absolutePath()))
        return reject(QStringLiteral("Cannot read the document asset: %1").arg(source));
    if (to.exists())
        return (to.isFile() && sameContents(source, destination)) ||
               reject(QStringLiteral("A different document asset already exists: %1").arg(destination));
    if (!QFile::copy(source, destination))
        return reject(QStringLiteral("Cannot copy the document asset to %1").arg(destination));
    mCreatedFiles.append(destination);
    return true;
}

bool UBDocumentPageCopy::writeNewFile(const QString& path, const QByteArray& content)
{
    QFile output(path);
    if (!createDirectory(QFileInfo(path).absolutePath()) || !output.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return reject(QStringLiteral("Cannot create the copied page: %1").arg(path));
    mCreatedFiles.append(path);
    if (output.write(content) != content.size() || !output.flush())
        return reject(QStringLiteral("Cannot write the complete copied page: %1").arg(output.errorString()));
    return true;
}

bool UBDocumentPageCopy::reject(const QString& error)
{
    if (mError.isEmpty())
        mError = error;
    return false;
}
