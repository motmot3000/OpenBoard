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

#include "api/openboard/UBOpenBoardAPI.h"
#include "api/core/UBAPIValue.h"
#include "api/core/UBAPIWorkScope.h"
#include "adaptors/UBExportDocument.h"
#include "adaptors/UBExportPDF.h"
#include "core/UBApplication.h"
#include "core/UBDocumentManager.h"
#include "core/UBPersistenceManager.h"
#include "document/UBDocument.h"
#include "document/UBDocumentProxy.h"
#include "document/UBDocumentToc.h"
#include "document/UBDocumentController.h"
#include "domain/UBGraphicsScene.h"

#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QPointer>
#include <QSaveFile>
#include <QSet>
#include <QSignalBlocker>
#include <QTemporaryDir>

namespace {
bool validName(const QString& name)
{
    return !name.trimmed().isEmpty() && name.size() <= 255 && name != "." && name != ".."
        && !name.contains('/') && !name.contains('\\') && !name.contains(QChar::Null);
}

QJsonObject documentInfo(const std::shared_ptr<UBDocument>& document)
{
    QJsonArray pages;
    for (int index = 0; index < document->pageCount(); ++index)
        pages.append(document->toc()->uuid(index).toString(QUuid::WithoutBraces));
    return {{"documentId", document->proxy()->uuid().toString(QUuid::WithoutBraces)},
            {"name", document->proxy()->name()}, {"pageIds", pages},
            {"documentRevision", document->toc()->revision().toString(QUuid::WithoutBraces)}};
}

// Mirrors the rename editor of the documents interface: siblings of the same kind keep distinct names.
bool nameTaken(const UBDocumentTreeModel* model, const QModelIndex& index, const QString& name)
{
    const auto* node = model->nodeFromIndex(index);
    if (!node)
    {
        return false;
    }
    const QModelIndex parent = index.parent();
    for (int row = 0; row < model->rowCount(parent); ++row)
    {
        const QModelIndex sibling = model->index(row, 0, parent);
        const auto* other = model->nodeFromIndex(sibling);
        if (sibling != index && other && other->nodeType() == node->nodeType() && other->nodeName() == name)
        {
            return true;
        }
    }
    return false;
}
}

void UBOpenBoardAPI::registerDocumentActions()
{
    using namespace UBAPIValue;
    for (const QString& name : {QString("folder.create"), QString("document.create")}) {
        const QJsonObject result = name == "folder.create"
            ? objectSchema({{"folderId", string()}, {"name", string()}}, {"folderId", "name"})
            : objectSchema({{"documentId", string()}, {"name", string()}, {"pageIds", stringArray()},
                            {"documentRevision", string()}}, {"documentId", "name", "pageIds", "documentRevision"});
        registerAction(name, objectSchema({{"folderId", string()}, {"name", string()}}, {"folderId", "name"}),
            [this, name](const QString& id, const QJsonObject& args) {
            auto* persistence = UBPersistenceManager::persistenceManager();
            auto* model = persistence->mDocumentTreeStructureModel;
            const auto parent = mScope->folder(args.value("folderId").toString());
            if (!parent.isValid()) { fail(id, "NOT_FOUND", "The work folder no longer exists."); return; }
            if (!validName(args.value("name").toString())) { fail(id, "INVALID_ARGUMENT", "Supply a valid name."); return; }
            const QString title = model->adjustNameForParentIndex(args.value("name").toString(), parent);
            QPointer<UBOpenBoardAPI> guard(this);
            if (name == "folder.create") {
                const QPersistentModelIndex folder = model->addCatalog(title, parent);
                if (!guard || isClosed()) return;
                if (!folder.isValid() || !persistence->persistFolders()) {
                    if (folder.isValid()) model->removeRows(folder.row(), 1, folder.parent());
                    fail(id, "IO_ERROR", "The folder could not be saved."); return;
                }
                finish(id, QJsonObject{{"folderId", mScope->adoptFolder(folder)}, {"name", folder.data().toString()}});
            } else {
                const auto proxy = persistence->createDocument(model->virtualPathForIndex(parent), title);
                const auto document = proxy ? UBDocument::getDocument(proxy) : nullptr;
                if (!guard || isClosed()) return;
                if (!document || document->pageCount() == 0 || !document->isPageStructureReady()) {
                    if (proxy) persistence->deleteDocument(proxy);
                    fail(id, "IO_ERROR", "The document could not be created."); return;
                }
                if (!mScope->adoptDocument(document)) { fail(id, "CONTEXT_CHANGED", "The work scope is closed."); return; }
                finish(id, documentInfo(document));
            }
        }, result);
    }

    registerAction("document.move",
        objectSchema({{"documentId", string()}, {"folderId", string()},
                      {"expectedFolderId", string()}, {"expectedRevision", string()}}, {"documentId", "folderId"}),
        [this](const QString& id, const QJsonObject& args) {
        const auto document = requireDocument(id, args.value("documentId").toString());
        if (!document) return;
        auto* persistence = UBPersistenceManager::persistenceManager();
        auto* model = persistence->mDocumentTreeStructureModel;
        const auto destination = mScope->folder(args.value("folderId").toString());
        if (!destination.isValid()) { fail(id, "NOT_FOUND", "The work folder no longer exists."); return; }
        const QPersistentModelIndex source = model->indexForProxy(document->proxy());
        const QPersistentModelIndex previous = source.parent();
        if (!source.isValid()) { fail(id, "NOT_FOUND", "The document is not in the native document tree."); return; }
        if (args.contains("expectedFolderId")) {
            const QModelIndex expected = mScope->folder(args.value("expectedFolderId").toString());
            if (!expected.isValid() || source.parent() != expected) {
                fail(id, "CONTEXT_CHANGED", "The document is no longer in the expected folder."); return;
            }
        }
        if (args.contains("expectedRevision") &&
            document->toc()->revision() != QUuid(args.value("expectedRevision").toString())) {
            fail(id, "CONTEXT_CHANGED", "The document revision changed since the request was prepared."); return;
        }
        QPointer<UBOpenBoardAPI> guard(this);
        model->moveIndex(source, destination);
        if (!guard || isClosed()) return;
        if (source.parent() != destination || !persistence->persistFolders()) {
            if (previous.isValid()) model->moveIndex(source, previous);
            fail(id, "IO_ERROR", "The document move could not be saved."); return;
        }
        auto data = documentInfo(document);
        data.insert("folderId", args.value("folderId"));
        finish(id, data);
    },
        objectSchema({{"documentId", string()}, {"name", string()}, {"folderId", string()}, {"pageIds", stringArray()},
                      {"documentRevision", string()}}, {"documentId", "name", "folderId", "pageIds", "documentRevision"}));

    registerAction("document.import",
        objectSchema({{"folderId", string()}, {"url", string()}, {"resourceId", string()}}, {"folderId"}),
        [this](const QString& id, const QJsonObject& args) {
        if (args.contains("url") && args.contains("resourceId")) { fail(id, "INVALID_ARGUMENT", "Supply one import source."); return; }
        const QString folderId = args.value("folderId").toString();
        if (!mScope->folder(folderId).isValid()) { fail(id, "NOT_FOUND", "The work folder no longer exists."); return; }
        const auto import = [this, id, folderId](const QString& path) {
            const auto folder = mScope->folder(folderId);
            if (!folder.isValid()) { fail(id, "CONTEXT_CHANGED", "The import destination changed."); return; }
            if (!QFileInfo(path).isFile() || !QFileInfo(path).isReadable()) { fail(id, "IO_ERROR", "The import file cannot be read."); return; }
            auto* manager = UBDocumentManager::documentManager();
            if (!manager->importFileExtensions(true).contains(QFileInfo(path).suffix().toLower())) {
                fail(id, "UNSUPPORTED", "This document format is unsupported."); return;
            }
            auto* persistence = UBPersistenceManager::persistenceManager();
            QPointer<UBOpenBoardAPI> guard(this);
            UBNativeChangeScope origin(UBNativeChange::api(id));
            const auto document = manager->importFile(QFile(path), persistence->mDocumentTreeStructureModel->virtualPathForIndex(folder));
            if (!guard || isClosed()) return;
            if (!document || !document->isPageStructureReady() || document->pageCount() == 0) {
                if (document) persistence->deleteDocument(document->proxy());
                fail(id, "IO_ERROR", "The document import failed."); return;
            }
            if (!mScope->folder(folderId).isValid() || !mScope->adoptDocument(document)) {
                persistence->deleteDocument(document->proxy());
                fail(id, "CONTEXT_CHANGED", "The import destination changed."); return;
            }
            finish(id, documentInfo(document));
        };
        if (!args.contains("url") && !args.contains("resourceId")) {
            selectFile(id, false, UBDocumentManager::documentManager()->importFileFilter(true), import);
            return;
        }
        const QUrl url = args.contains("resourceId") ? resourceUrl(args.value("resourceId").toString()) : QUrl(args.value("url").toString());
        if (url.isEmpty()) { fail(id, "NOT_FOUND", "The import resource does not exist."); return; }
        if (url.isLocalFile()) { import(url.toLocalFile()); return; }
        fetchResource(id, url, [this, id, import](const QUrl& source, const QByteArray& bytes) {
            QTemporaryDir temporary;
            const QString path = temporary.filePath("import." + QFileInfo(source.path()).suffix());
            QSaveFile output(path);
            if (!temporary.isValid() || !output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
                fail(id, "IO_ERROR", "The downloaded document could not be saved."); return;
            }
            import(path);
        });
    },
        objectSchema({{"documentId", string()}, {"name", string()}, {"pageIds", stringArray()},
                      {"documentRevision", string()}}, {"documentId", "name", "pageIds", "documentRevision"}));

    registerAction("document.export",
        objectSchema({{"documentId", string()}, {"format", enumeration({"pdf", "openboard", "png"})},
                      {"pageIds", QJsonObject{{"type", "array"}, {"items", string()}, {"minItems", 1}}},
                      {"url", string()}}, {"documentId", "format"}),
        [this](const QString& id, const QJsonObject& args) {
        const auto document = requireDocument(id, args.value("documentId").toString());
        if (!document) return;
        const QString format = args.value("format").toString();
        const bool hasPageIds = args.contains("pageIds");
        if (format == "openboard" && hasPageIds) {
            fail(id, "UNSUPPORTED", "OpenBoard archive export does not support selecting individual pages."); return;
        }
        if (format == "png" && (!hasPageIds || args.value("pageIds").toArray().size() != 1)) {
            fail(id, "INVALID_ARGUMENT", "PNG export requires exactly one pageId in pageIds."); return;
        }
        QList<QUuid> requestedPageIds;
        if (hasPageIds) {
            const QJsonArray rawPageIds = args.value("pageIds").toArray();
            QSet<QUuid> seen;
            requestedPageIds.reserve(rawPageIds.size());
            for (const auto& entry : rawPageIds) {
                const QUuid pageUuid(entry.toString());
                if (pageUuid.isNull() || seen.contains(pageUuid)) {
                    fail(id, "INVALID_ARGUMENT", "pageIds must contain valid, distinct page identities."); return;
                }
                seen.insert(pageUuid);
                if (document->toc()->findUuid(pageUuid) < 0) {
                    fail(id, "NOT_FOUND", "The requested page does not exist in this document."); return;
                }
                requestedPageIds.append(pageUuid);
            }
        }
        const QString extension = format == "pdf" ? ".pdf" : format == "png" ? ".png" : ".ubz";
        const QString filter = format == "png" ? "PNG (*.png)" : "OpenBoard (*" + extension + ")";
        const auto valid = mScope->documentGuard(document->proxy()->uuid());
        const auto exportFile = [this, id, document, valid, format, hasPageIds, requestedPageIds, extension](QString path) {
            if (!valid()) { fail(id, "CONTEXT_CHANGED", "The export document is no longer available."); return; }
            if (!path.endsWith(extension, Qt::CaseInsensitive)) path += extension;
            QList<int> targetIndices;
            if (hasPageIds) {
                targetIndices.reserve(requestedPageIds.size());
                for (const QUuid& pageUuid : requestedPageIds) {
                    const int index = document->toc()->findUuid(pageUuid);
                    if (index < 0) {
                        fail(id, "CONTEXT_CHANGED", "A requested page no longer exists in the document."); return;
                    }
                    targetIndices.append(index);
                }
            } else {
                const int count = document->pageCount();
                targetIndices.reserve(count);
                for (int index = 0; index < count; ++index)
                    targetIndices.append(index);
            }
            QPointer<UBOpenBoardAPI> guard(this);
            QTemporaryDir temporary(QFileInfo(path).absolutePath() + "/.openboard-export-XXXXXX");
            const QString staged = temporary.filePath("document" + extension);
            bool written = false;
            if (format == "png") {
                const auto scene = document->loadScene(targetIndices.first(), false);
                if (!guard || isClosed()) return;
                if (!valid()) { fail(id, "CONTEXT_CHANGED", "The export document changed."); return; }
                if (!scene) { fail(id, "IO_ERROR", "The page could not be loaded for export."); return; }
                if (scene->isContentChangeInProgress()) { fail(id, "BUSY", "Finish editing before exporting."); return; }
                if (temporary.isValid()) {
                    const QSignalBlocker blocker(scene.get());
                    const bool wasModified = scene->isModified();
                    QSize targetSize = scene->sceneSize();
                    if (!targetSize.isValid() || targetSize.isEmpty())
                        targetSize = scene->normalizedSceneRect().size().toSize();
                    if (!targetSize.isValid() || targetSize.isEmpty())
                        targetSize = QSize(1280, 960);
                    constexpr int MaximumPngDimension = 8192;
                    if (targetSize.width() > MaximumPngDimension || targetSize.height() > MaximumPngDimension)
                        targetSize.scale(MaximumPngDimension, MaximumPngDimension, Qt::KeepAspectRatio);
                    QImage image(targetSize, QImage::Format_ARGB32);
                    image.fill(scene->isDarkBackground() ? Qt::black : Qt::white);
                    scene->setRenderingQuality(UBItem::RenderingQualityHigh, UBItem::CacheNotAllowed);
                    scene->setRenderingContext(UBGraphicsScene::NonScreen);
                    QPainter painter(&image);
                    painter.setRenderHint(QPainter::Antialiasing, true);
                    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
                    scene->render(&painter, QRectF(QPointF(), image.size()), scene->normalizedSceneRect(), Qt::KeepAspectRatio);
                    painter.end();
                    scene->setRenderingContext(UBGraphicsScene::Screen);
                    scene->setRenderingQuality(UBItem::RenderingQualityNormal, UBItem::CacheAllowed);
                    scene->setModified(wasModified);
                    QSaveFile stagedFile(staged);
                    written = stagedFile.open(QIODevice::WriteOnly) && image.save(&stagedFile, "PNG") && stagedFile.commit();
                }
            } else {
                auto* persistence = UBPersistenceManager::persistenceManager();
                for (int index : targetIndices) {
                    const auto scene = document->loadScene(index, false);
                    if (!guard || isClosed()) return;
                    if (!valid()) { fail(id, "CONTEXT_CHANGED", "The export document changed."); return; }
                    if (!scene) {
                        if (format == "pdf") continue;
                        fail(id, "IO_ERROR", "A page could not be loaded for export."); return;
                    }
                    if (scene->isContentChangeInProgress()) { fail(id, "BUSY", "Finish editing before exporting."); return; }
                    if (!persistence->persistDocumentSceneImmediately(document->proxy(), scene, document->toc()->pageId(index))) {
                        fail(id, "IO_ERROR", "A page could not be saved for export."); return;
                    }
                }
                persistence->waitForAllSaved();
                if (!guard || isClosed()) return;
                if (!valid() || !document->toc()->save()) { fail(id, "IO_ERROR", "The document could not be saved for export."); return; }
                if (temporary.isValid()) {
                    if (format == "pdf") {
                        UBExportPDF exporter;
                        written = hasPageIds
                            ? exporter.persistsDocumentPages(document->proxy(), staged, targetIndices)
                            : exporter.persistsDocument(document->proxy(), staged);
                    } else {
                        UBExportDocument exporter;
                        written = exporter.persistsDocument(document->proxy(), staged);
                    }
                }
            }
            if (!guard || isClosed()) return;
            if (!valid()) { fail(id, "CONTEXT_CHANGED", "The export document changed."); return; }
            QFile input(staged);
            QSaveFile output(path);
            if (!written || QFileInfo(staged).size() == 0 || !input.open(QIODevice::ReadOnly) || !output.open(QIODevice::WriteOnly)) {
                fail(id, "IO_ERROR", "The export file could not be produced."); return;
            }
            while (!input.atEnd()) {
                const QByteArray chunk = input.read(1024 * 1024);
                if (input.error() != QFileDevice::NoError || output.write(chunk) != chunk.size()) {
                    fail(id, "IO_ERROR", "The export file could not be written."); return;
                }
            }
            if (!output.commit()) { fail(id, "IO_ERROR", "The export file could not be committed."); return; }
            finish(id, QJsonObject{{"url", QUrl::fromLocalFile(path).toString()}, {"bytes", static_cast<double>(QFileInfo(path).size())}});
        };
        if (!args.contains("url")) selectFile(id, true, filter, exportFile);
        else {
            const QUrl url(args.value("url").toString());
            if (!url.isLocalFile() || url.toLocalFile().isEmpty()) { fail(id, "INVALID_ARGUMENT", "Export requires a local file URL."); return; }
            if (!mScope->isDestinationAuthorized(url.toLocalFile())) {
                fail(id, "INVALID_ARGUMENT", "Export destinations must be authorized by the native host "
                                             "or selected through the native file dialog."); return;
            }
            exportFile(url.toLocalFile());
        }
    },
        objectSchema({{"url", string()}, {"bytes", number()}}, {"url", "bytes"}));

    const auto documentResult = objectSchema({{"documentId", string()}, {"name", string()}, {"pageIds", stringArray()},
                                              {"documentRevision", string()}},
                                             {"documentId", "name", "pageIds", "documentRevision"});
    const auto renamable = [this](const QString& id, const UBDocumentTreeModel* model, const QModelIndex& index,
                                  const QString& name)
    {
        if (!model->isOkToRename(index))
        {
            fail(id, "PROTECTED_CONTENT", "This item cannot be renamed.");
            return false;
        }
        if (nameTaken(model, index, name))
        {
            fail(id, "INVALID_ARGUMENT", "Another item of the same kind already has this name.");
            return false;
        }
        return true;
    };

    registerAction("document.rename", objectSchema({{"documentId", string()}, {"name", string()}}, {"documentId", "name"}),
                   [this, renamable](const QString& id, const QJsonObject& args)
    {
        const QString name = args.value("name").toString();
        if (!validName(name))
        {
            fail(id, "INVALID_ARGUMENT", "Supply a valid name.");
            return;
        }
        const auto document = requireDocument(id, args.value("documentId").toString());
        if (!document)
        {
            return;
        }
        auto* model = UBPersistenceManager::persistenceManager()->mDocumentTreeStructureModel;
        const QModelIndex index = model->indexForProxy(document->proxy());
        if (!index.isValid())
        {
            fail(id, "NOT_FOUND", "The document is not in the native document tree.");
            return;
        }
        if (!renamable(id, model, index, name))
        {
            return;
        }
        if (!model->setData(index, name, Qt::EditRole))
        {
            fail(id, "IO_ERROR", "The document could not be renamed.");
            return;
        }
        finish(id, documentInfo(document));
    },
        documentResult);

    registerAction("folder.rename", objectSchema({{"folderId", string()}, {"name", string()}}, {"folderId", "name"}),
                   [this, renamable](const QString& id, const QJsonObject& args)
    {
        const QString name = args.value("name").toString();
        if (!validName(name))
        {
            fail(id, "INVALID_ARGUMENT", "Supply a valid name.");
            return;
        }
        const QPersistentModelIndex folder = mScope->folder(args.value("folderId").toString());
        if (!folder.isValid())
        {
            fail(id, "NOT_FOUND", "The work folder no longer exists.");
            return;
        }
        auto* persistence = UBPersistenceManager::persistenceManager();
        auto* model = persistence->mDocumentTreeStructureModel;
        if (!renamable(id, model, folder, name))
        {
            return;
        }
        const QString previous = folder.data().toString();
        if (!model->setData(folder, name, Qt::EditRole))
        {
            fail(id, "IO_ERROR", "The folder could not be renamed.");
            return;
        }
        // The documents interface saves the folder tree only when OpenBoard closes.
        if (!persistence->persistFolders())
        {
            model->setData(folder, previous, Qt::EditRole);
            fail(id, "IO_ERROR", "The folder could not be saved.");
            return;
        }
        finish(id, QJsonObject{{"folderId", args.value("folderId")}, {"name", folder.data().toString()}});
    },
        objectSchema({{"folderId", string()}, {"name", string()}}, {"folderId", "name"}));

    registerAction("document.duplicate", objectSchema({{"documentId", string()}}, {"documentId"}),
                   [this](const QString& id, const QJsonObject& args)
    {
        const auto document = requireDocument(id, args.value("documentId").toString());
        if (!document)
        {
            return;
        }
        auto* persistence = UBPersistenceManager::persistenceManager();
        auto* model = persistence->mDocumentTreeStructureModel;
        const QPersistentModelIndex source = model->indexForProxy(document->proxy());
        if (!source.isValid())
        {
            fail(id, "NOT_FOUND", "The document is not in the native document tree.");
            return;
        }
        if (model->inTrash(source))
        {
            fail(id, "UNAVAILABLE", "A document in the trash cannot be duplicated.");
            return;
        }
        // The copy is made from the saved files: save the pages first.
        const auto valid = mScope->documentGuard(document->proxy()->uuid());
        QPointer<UBOpenBoardAPI> guard(this);
        for (int index = 0; index < document->pageCount(); ++index)
        {
            const auto scene = document->loadScene(index, false);
            if (!guard || isClosed())
            {
                return;
            }
            if (!valid() || !source.isValid())
            {
                fail(id, "CONTEXT_CHANGED", "The document changed.");
                return;
            }
            if (!scene || scene->isContentChangeInProgress())
            {
                fail(id, "BUSY", "Finish editing before duplicating.");
                return;
            }
            if (!persistence->persistDocumentSceneImmediately(document->proxy(), scene, document->toc()->pageId(index)))
            {
                fail(id, "IO_ERROR", "A page could not be saved before duplicating.");
                return;
            }
        }
        persistence->waitForAllSaved();
        if (!guard || isClosed())
        {
            return;
        }
        if (!valid() || !source.isValid() || !document->toc()->save())
        {
            fail(id, "IO_ERROR", "The document could not be saved before duplicating.");
            return;
        }
        const auto proxy = model->proxyForIndex(
            model->copyIndexToNewParent(source, source.parent(), UBDocumentTreeModel::aContentCopy));
        const auto duplicate = proxy ? UBDocument::getDocument(proxy) : nullptr;
        if (!guard || isClosed())
        {
            return;
        }
        if (!duplicate || !duplicate->isPageStructureReady() || duplicate->pageCount() == 0)
        {
            fail(id, "IO_ERROR", "The document could not be duplicated.");
            return;
        }
        if (!mScope->adoptDocument(duplicate))
        {
            fail(id, "CONTEXT_CHANGED", "The work scope is closed.");
            return;
        }
        finish(id, documentInfo(duplicate));
    },
        documentResult);
}
