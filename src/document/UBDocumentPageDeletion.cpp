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

#include "UBDocument.h"
#include "UBDocumentController.h"
#include "UBDocumentPageCopy.h"
#include "UBDocumentPageRemoval.h"
#include "UBDocumentProxy.h"
#include "UBDocumentToc.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QScopedValueRollback>
#include <QTemporaryDir>
#include <algorithm>
#include <vector>

#include "adaptors/UBMetadataDcSubsetAdaptor.h"
#include "board/UBBoardController.h"
#include "core/UBApplication.h"
#include "core/UBPersistenceManager.h"
#include "core/UBSettings.h"
#include "domain/UBGraphicsScene.h"
#include "frameworks/UBStringUtils.h"
#include "gui/UBMainWindow.h"
#include "gui/UBThumbnailScene.h"

bool UBDocument::deletePages(QList<int> indexes, bool approve)
{
    if (indexes.isEmpty())
        return true;
    UBPageMutationOptions options;
    options.change = UBNativeChange::user();
    return deletePages(indexes, options, approve) == PageDeletionResult::Succeeded;
}

UBDocument::PageDeletionResult UBDocument::deletePages(QList<int> indexes,
                                                      const UBPageMutationOptions& options, bool approve)
{
    if (mPageMutationInProgress)
        return PageDeletionResult::Busy;
    if (mPageRecoveryFailed)
        return PageDeletionResult::IOError;
    if (!options.accepts(mToc->revision()))
        return PageDeletionResult::ContextChanged;
    if (indexes.isEmpty())
        return PageDeletionResult::InvalidArgument;
    std::sort(indexes.begin(), indexes.end());
    if (std::adjacent_find(indexes.begin(), indexes.end()) != indexes.end())
        return PageDeletionResult::InvalidArgument;

    QScopedValueRollback<bool> mutation(mPageMutationInProgress, true);
    const QUuid revision = mToc->revision();
    assureHeaderLoaderFinished();
    const auto contextIsValid = [&] { return revision == mToc->revision() && options.accepts(revision); };
    if (!contextIsValid())
        return PageDeletionResult::ContextChanged;
    if (indexes.first() < 0 || indexes.last() >= pageCount())
        return PageDeletionResult::OutOfRange;
    if ((options.change.origin == UBNativeChange::Origin::API && indexes.first() == 0)
        || indexes.size() >= pageCount())
    {
        return PageDeletionResult::ProtectedContent;
    }

    if (approve)
    {
        const bool accepted = indexes.size() > 1
            ? UBApplication::mainWindow->yesNoQuestion(
                UBDocumentController::tr("Moving %1 pages of the document \"%2\" to trash")
                    .arg(QString::number(indexes.size()), mProxy->name()),
                UBDocumentController::tr("You are about to move %1 pages of the document \"%2\" to trash. Are you sure ?")
                    .arg(QString::number(indexes.size()), mProxy->name()), QPixmap(":/images/trash-document-page.png"))
            : UBApplication::mainWindow->yesNoQuestion(
                UBDocumentController::tr("Remove page %1").arg(indexes.first() + 1),
                UBDocumentController::tr("You are about to remove page %1 of the document \"%2\". Are you sure ?")
                    .arg(indexes.first() + 1).arg(mProxy->name()), QPixmap(":/images/trash-document-page.png"));
        if (!accepted)
            return PageDeletionResult::Cancelled;
        if (!contextIsValid())
            return PageDeletionResult::ContextChanged;
    }

    QHash<QUuid, QUuid> replacements;
    for (const int index : indexes)
    {
        int next = index + 1;
        while (next < pageCount() && std::binary_search(indexes.cbegin(), indexes.cend(), next))
            ++next;
        if (next == pageCount())
        {
            next = index - 1;
            while (std::binary_search(indexes.cbegin(), indexes.cend(), next))
                --next;
        }
        replacements.insert(mToc->uuid(index), mToc->uuid(next));
    }
    // Load a replacement before committing removal of the currently displayed page.
    const auto active = UBApplication::boardController->activeScene();
    if (active && active->document() == mProxy && replacements.contains(active->uuid()))
    {
        if (!loadScene(mToc->findUuid(replacements.value(active->uuid())), false))
            return PageDeletionResult::IOError;
        if (!contextIsValid())
            return PageDeletionResult::ContextChanged;
    }

    auto* persistence = UBPersistenceManager::persistenceManager();
    QTemporaryDir trashDirectory(persistence->generateUniqueDocumentPath() + "-XXXXXX");
    if (!trashDirectory.isValid())
        return PageDeletionResult::IOError;
    auto trash = std::make_shared<UBDocumentProxy>();
    trash->setPersistencePath(trashDirectory.path());
    trash->setDefaultDocumentSize(mProxy->defaultDocumentSize());
    trash->setMetaData(UBSettings::documentName, mProxy->name());
    trash->setMetaData(UBSettings::documentGroupName, UBSettings::trashedDocumentGroupNamePrefix);
    trash->setMetaData(UBSettings::documentVersion, UBSettings::currentFileVersion);
    trash->setMetaData(UBSettings::documentDate, UBStringUtils::toUtcIsoDateTime(QDateTime::currentDateTime()));
    UBDocumentToc trashToc(trashDirectory.path());
    std::vector<std::unique_ptr<UBDocumentPageCopy>> copies;
    QStringList originalFiles;
    QSet<QString> referencedFiles;
    for (int index = 0; index < pageCount(); ++index)
    {
        referencedFiles.insert(QFileInfo(sceneFile(index)).fileName());
        referencedFiles.insert(QFileInfo(thumbnailFile(index)).fileName());
    }
    for (const int index : indexes)
    {
        const auto scene = loadScene(index, false);
        if (!scene || !contextIsValid())
            return contextIsValid() ? PageDeletionResult::IOError : PageDeletionResult::ContextChanged;
        const int sourceId = mToc->pageId(index);
        if (!persistence->persistDocumentSceneImmediately(mProxy, scene, sourceId))
            return PageDeletionResult::IOError;
        if (!contextIsValid())
            return PageDeletionResult::ContextChanged;
        const int targetIndex = trashToc.pageCount();
        const int targetId = trashToc.insert(targetIndex);
        QString error;
        auto copy = UBDocumentPageCopy::prepare(
            {sceneFile(index), thumbnailFile(index)},
            {trashDirectory.path() + persistence->sceneFilenameForId(targetId),
             trashDirectory.path() + persistence->thumbnailFilenameForId(targetId)},
            scene->relativeDependencies(), UBSettings::uniboardDocumentNamespaceUri, &error);
        if (!copy)
        {
            qWarning() << "Could not prepare pages for trash:" << error;
            return PageDeletionResult::IOError;
        }
        trashToc.setUuid(targetIndex, copy->pageUuid());
        trashToc.setAssets(targetIndex, copy->assets());
        copies.push_back(std::move(copy));
        originalFiles.append(QFileInfo(sceneFile(index)).fileName());
        if (QFileInfo::exists(thumbnailFile(index)))
            originalFiles.append(QFileInfo(thumbnailFile(index)).fileName());
    }
    if (!trashToc.save() || !UBMetadataDcSubsetAdaptor::persist(trash))
        return PageDeletionResult::IOError;
    if (!contextIsValid())
        return PageDeletionResult::ContextChanged;

    auto* thumbnails = thumbnailScene();
    // No queued writer may recreate a file after it has been staged for removal.
    for (const int index : indexes)
        persistence->cancelDocumentSceneWrites(mProxy, mToc->pageId(index));
    QString error;
    auto removal = UBDocumentPageRemoval::prepare(mProxy->persistencePath(), originalFiles, &error);
    if (!removal)
    {
        mPageRecoveryFailed = !UBDocumentPageRemoval::recover(mProxy->persistencePath(), referencedFiles, &error);
        qWarning() << "Could not stage page removal:" << error;
        return PageDeletionResult::IOError;
    }
    const UBDocumentToc checkpoint(*mToc, mProxy->persistencePath());
    QStringList affectedPageIds;
    for (const int index : indexes)
        affectedPageIds.append(mToc->uuid(index).toString(QUuid::WithoutBraces));
    for (auto it = indexes.crbegin(); it != indexes.crend(); ++it)
        mToc->remove(*it);
    if (!mToc->save())
    {
        mToc->restoreCheckpoint(checkpoint);
        mPageRecoveryFailed = !removal->rollback();
        return PageDeletionResult::IOError;
    }

    trashDirectory.setAutoRemove(false);
    for (auto& copy : copies)
        copy->commit();
    removal->commit();
    for (auto it = indexes.crbegin(); it != indexes.crend(); ++it)
        thumbnails->deleteThumbnail(*it, false);
    thumbnails->renumberThumbnails(indexes.first());
    thumbnails->arrangeThumbnails(indexes.first());
    mProxy->setMetaData(UBSettings::documentUpdatedAt, UBStringUtils::toUtcIsoDateTime(QDateTime::currentDateTime()));
    persistence->persistDocumentMetadata(mProxy);
    emit persistence->documentPagesRemoved(this, replacements, options.change);
    // Retain cached scene instances until the commit and active-page handoff succeed.
    for (const int index : indexes)
        persistence->forgetDocumentScene(mProxy, checkpoint.pageId(index));
    emit persistence->documentPagesChanged(this, QStringLiteral("delete"), affectedPageIds, options.change);
    for (auto it = indexes.crbegin(); it != indexes.crend(); ++it)
        emit persistence->documentSceneDeleted(this, *it);
    persistence->mDocumentTreeStructureModel->addDocument(trash);
    return PageDeletionResult::Succeeded;
}
