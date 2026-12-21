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

#include "api/core/UBAPIWorkScope.h"

#include <QDir>
#include <QFileInfo>

#include "document/UBDocument.h"
#include "document/UBDocumentProxy.h"
#include "document/UBDocumentToc.h"
#include "document/UBDocumentController.h"

bool UBAPIWorkScope::adoptDocument(const std::shared_ptr<UBDocument>& document)
{
    if (!mValid || !document || !document->proxy() || document->proxy()->uuid().isNull())
        return false;
    const QUuid id = document->proxy()->uuid();
    const auto existing = mDocuments.value(id);
    if (existing && existing != document)
        return false;
    mDocuments.insert(id, document);
    return true;
}

void UBAPIWorkScope::setScopedDocument(const std::shared_ptr<UBDocument>& document, const QUuid& pageId)
{
    if (!mValid)
    {
        return;
    }

    mDocuments.clear();
    mPage = pageId;

    if (document && document->proxy() && !document->proxy()->uuid().isNull())
    {
        mDocuments.insert(document->proxy()->uuid(), document);
    }
}

std::shared_ptr<UBDocument> UBAPIWorkScope::document(const QUuid& id) const
{
    if (!mValid || id.isNull())
        return {};
    const auto document = mDocuments.value(id);
    if (!document || document->proxy()->uuid() != id || !QFileInfo(document->proxy()->persistencePath()).isDir())
        return {};
    return document;
}

bool UBAPIWorkScope::containsPage(const QUuid& documentId, const QUuid& pageId) const
{
    return document(documentId) && (mPage.isNull() || mPage == pageId);
}

QString UBAPIWorkScope::adoptFolder(const QModelIndex& folder)
{
    const auto* model = qobject_cast<const UBDocumentTreeModel*>(folder.model());
    if (!mValid || !folder.isValid() || !model || !model->isCatalog(folder) || model->inTrash(folder)) return {};
    for (auto it = mFolders.constBegin(); it != mFolders.constEnd(); ++it)
        if (it.value() == folder) return it.key();
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    mFolders.insert(id, folder);
    return id;
}

QModelIndex UBAPIWorkScope::folder(const QString& id) const
{
    const QModelIndex index = mValid ? mFolders.value(id) : QPersistentModelIndex{};
    const auto* model = qobject_cast<const UBDocumentTreeModel*>(index.model());
    return index.isValid() && model && !model->inTrash(index) ? index : QModelIndex{};
}

std::function<bool()> UBAPIWorkScope::pageGuard(const QUuid& documentId, const QUuid& pageId)
{
    const std::weak_ptr<UBAPIWorkScope> owner = shared_from_this();
    return [owner, documentId, pageId]
    {
        const auto scope = owner.lock();
        const auto document = scope && scope->containsPage(documentId, pageId) ? scope->document(documentId) : nullptr;
        return document && document->isPageStructureReady() && document->toc()->findUuid(pageId) >= 0;
    };
}

std::function<bool()> UBAPIWorkScope::documentGuard(const QUuid& documentId)
{
    const std::weak_ptr<UBAPIWorkScope> owner = shared_from_this();
    return [owner, documentId]
    {
        const auto scope = owner.lock();
        const auto document = scope ? scope->document(documentId) : nullptr;
        return document && document->isPageStructureReady();
    };
}

void UBAPIWorkScope::authorizeDestination(const QString& directory)
{
    if (!mValid || directory.isEmpty()) return;
    const QFileInfo info(QDir::cleanPath(directory));
    const QString canonical = info.canonicalFilePath();
    const QString path = canonical.isEmpty() ? info.absoluteFilePath() : canonical;
    if (!path.isEmpty() && !mAuthorizedDestinations.contains(path))
        mAuthorizedDestinations.append(path);
}

bool UBAPIWorkScope::isDestinationAuthorized(const QString& filePath) const
{
    if (!mValid || filePath.isEmpty() || filePath.contains(QChar::Null))
    {
        return false;
    }

    const QString cleaned = QDir::cleanPath(filePath);
    const QFileInfo targetInfo(cleaned);
    if (targetInfo.isSymLink())
    {
        return false;
    }

    // Walk up to the nearest existing ancestor so symlinks in parent directories
    // cannot escape an authorized root when the target file does not yet exist.
    QString current = targetInfo.absoluteFilePath();
    QStringList tail;
    while (!current.isEmpty())
    {
        const QFileInfo currentInfo(current);
        if (currentInfo.isSymLink())
        {
            return false;
        }
        if (currentInfo.exists())
        {
            const QString canonical = currentInfo.canonicalFilePath();
            if (canonical.isEmpty())
            {
                return false;
            }
            QString candidate = canonical;
            for (auto it = tail.crbegin(); it != tail.crend(); ++it)
            {
                candidate += QLatin1Char('/') + *it;
            }
            for (const QString& directory : mAuthorizedDestinations)
            {
                if (candidate == directory || candidate.startsWith(directory + QLatin1Char('/')))
                {
                    return true;
                }
            }
            return false;
        }
        const QString fileName = currentInfo.fileName();
        const QString parent = currentInfo.absolutePath();
        if (fileName.isEmpty() || parent == current)
        {
            break;
        }
        tail.append(fileName);
        current = parent;
    }
    return false;
}

void UBAPIWorkScope::invalidate()
{
    if (!mValid) return;
    mValid = false;
    mDocuments.clear();
    mFolders.clear();
    mAuthorizedDestinations.clear();
    const auto cleanup = std::move(mCleanup);
    for (auto it = cleanup.rbegin(); it != cleanup.rend(); ++it) (*it)();
}

void UBAPIWorkScope::onCleanup(std::function<void()> cleanup)
{
    if (mValid) mCleanup.push_back(std::move(cleanup)); else cleanup();
}

bool UBAPIWorkScope::isValid() const
{
    return mValid;
}
