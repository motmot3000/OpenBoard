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

#include <QHash>
#include <QStringList>
#include <QUuid>
#include <QPersistentModelIndex>

#include <functional>
#include <memory>
#include <vector>

class UBDocument;

// Only native owners can grant access. Document identifiers supplied by JavaScript
// never adopt a document or extend the lifetime of an invalidated work scope.
class UBAPIWorkScope final : public std::enable_shared_from_this<UBAPIWorkScope>
{
public:
    ~UBAPIWorkScope() { invalidate(); }
    bool adoptDocument(const std::shared_ptr<UBDocument>& document);
    // With a page identity, only that page of the document can be read or edited.
    void setScopedDocument(const std::shared_ptr<UBDocument>& document, const QUuid& pageId = {});
    QString adoptFolder(const QModelIndex& folder);
    QModelIndex folder(const QString& id) const;
    QHash<QString, QPersistentModelIndex> folders() const { return mValid ? mFolders : QHash<QString, QPersistentModelIndex>{}; }
    std::shared_ptr<UBDocument> document(const QUuid& id) const;
    bool containsPage(const QUuid& documentId, const QUuid& pageId) const;
    // Guards capture this scope weakly: they fail closed once the scope is invalidated or destroyed.
    std::function<bool()> pageGuard(const QUuid& documentId, const QUuid& pageId);
    std::function<bool()> documentGuard(const QUuid& documentId);
    void authorizeDestination(const QString& directory);
    bool isDestinationAuthorized(const QString& filePath) const;
    void invalidate();
    void onCleanup(std::function<void()> cleanup);
    bool isValid() const;

private:
    QHash<QUuid, std::shared_ptr<UBDocument>> mDocuments;
    QUuid mPage;
    QHash<QString, QPersistentModelIndex> mFolders;
    QStringList mAuthorizedDestinations;
    std::vector<std::function<void()>> mCleanup;
    bool mValid = true;
};
