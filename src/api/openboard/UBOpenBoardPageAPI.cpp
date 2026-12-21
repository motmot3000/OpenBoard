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
#include "api/core/UBAPIWorkScope.h"

#include <QBuffer>
#include <QImageReader>
#include <QJsonArray>
#include <QPointer>

#include "board/UBBoardController.h"
#include "core/UBApplication.h"
#include "document/UBDocument.h"
#include "document/UBDocumentProxy.h"
#include "document/UBDocumentToc.h"
#include "domain/UBGraphicsScene.h"

std::shared_ptr<UBDocument> UBOpenBoardAPI::requireDocument(const QString& requestId, const QString& documentId)
{
    const QUuid uuid(documentId);
    if (uuid.isNull())
    {
        fail(requestId, "INVALID_ARGUMENT", "The document identifier is invalid.");
        return {};
    }
    const auto document = mScope->document(uuid);
    if (!document)
    {
        fail(requestId, "NOT_FOUND", "The document is not available in this work scope.");
        return {};
    }
    if (!document->isPageStructureReady())
    {
        fail(requestId, "UNAVAILABLE", "The document page structure is still loading.");
        return {};
    }
    if (document->isPageMutationInProgress())
    {
        fail(requestId, "BUSY", "The document page structure is being changed.");
        return {};
    }
    return document;
}

void UBOpenBoardAPI::registerPageCommands()
{
    // Page structure mutations use optimistic concurrency: the caller passes the last
    // known document revision and gets CONTEXT_CHANGED when the structure has moved on.
    const QJsonObject identifier{{"type", "string"}};
    const QJsonObject documentSchema = objectSchema({{"documentId", identifier}}, {"documentId"});
    const QJsonObject pageSchema = objectSchema({{"documentId", identifier}, {"pageId", identifier}}, {"documentId", "pageId"});

    for (const bool multiple : {false, true})
    {
        const QString key = multiple ? "pageIds" : "pageId";
        const QJsonObject pages = multiple ? QJsonObject{{"type", "array"}, {"items", identifier}} : identifier;
        const QJsonObject schema = objectSchema({{"documentId", identifier}, {key, pages}, {"expectedRevision", identifier},
            {"confirmation", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"ask", "none"}}}}},
            {"documentId", key, "expectedRevision"});
        registerCommand(multiple ? "deletePages" : "deletePage", schema,
                        [this, multiple, key](const QString& id, const QJsonObject& parameters)
        {
            const bool askConfirmation = parameters.value("confirmation").toString("ask") == "ask";
            if (!askConfirmation && hostProfile() != UBAPIHostProfile::TestHost)
            {
                fail(id, "PERMISSION_DENIED", "Unconfirmed page deletion is restricted to the test host.",
                     {{"hostProfile", UBAPIProfiles::name(hostProfile())}});
                return;
            }
            const auto document = requireDocument(id, parameters.value("documentId").toString());
            if (!document)
                return;
            const QUuid revision(parameters.value("expectedRevision").toString());
            if (revision.isNull())
            {
                fail(id, "INVALID_ARGUMENT", "The expected revision is invalid.");
                return;
            }
            if (revision != document->toc()->revision())
            {
                fail(id, "CONTEXT_CHANGED", "The document page order has changed.");
                return;
            }
            const QJsonArray values = multiple ? parameters.value(key).toArray() : QJsonArray{parameters.value(key)};
            if (values.isEmpty())
            {
                fail(id, "INVALID_ARGUMENT", "At least one distinct page must be specified.");
                return;
            }
            QSet<QUuid> seen;
            QList<int> indexes;
            QJsonArray pageIds;
            for (const auto& value : values)
            {
                const QUuid pageId(value.toString());
                if (pageId.isNull() || seen.contains(pageId))
                {
                    fail(id, "INVALID_ARGUMENT", "The page identifiers must be valid and distinct.");
                    return;
                }
                const int index = document->toc()->findUuid(pageId);
                if (index < 0)
                {
                    fail(id, "NOT_FOUND", "A page does not exist in this document.");
                    return;
                }
                seen.insert(pageId);
                indexes.append(index);
                pageIds.append(pageId.toString(QUuid::WithoutBraces));
            }
            QPointer<UBOpenBoardAPI> guard(this);
            const auto documentIsValid = mScope->documentGuard(document->proxy()->uuid());
            const auto isValid = [guard, documentIsValid] { return guard && !guard->isClosed() && documentIsValid(); };
            const UBPageMutationOptions options{revision, UBNativeChange::api(id), isValid};
            const auto result = document->deletePages(indexes, options, askConfirmation);
            if (!guard)
                return;
            using Result = UBDocument::PageDeletionResult;
            QString error;
            switch (result)
            {
                case Result::Succeeded: break;
                case Result::InvalidArgument: error = "INVALID_ARGUMENT"; break;
                case Result::OutOfRange: error = "OUT_OF_RANGE"; break;
                case Result::ProtectedContent: error = "PROTECTED_CONTENT"; break;
                case Result::ContextChanged: error = "CONTEXT_CHANGED"; break;
                case Result::Busy: error = "BUSY"; break;
                case Result::Cancelled: error = "CANCELLED"; break;
                case Result::IOError: error = "IO_ERROR"; break;
            }
            if (!error.isEmpty())
            {
                fail(id, error, result == Result::Cancelled ? "Page removal was cancelled." : "The pages could not be removed.");
                return;
            }
            QJsonObject data{{"documentId", document->proxy()->uuid().toString(QUuid::WithoutBraces)},
                             {"pageIds", pageIds}, {"activePage", context()},
                             {"documentRevision", document->toc()->revision().toString(QUuid::WithoutBraces)}};
            if (!multiple)
                data.insert("pageId", pageIds.first());
            finish(id, data);
        }, UBAPIProfiles::Internal);
    }

    for (const auto& command : QStringList{"insertPage", "movePage", "copyPage"})
    {
        const bool insertion = command == QLatin1String("insertPage");
        const bool copying = command == QLatin1String("copyPage");
        const QString indexKey = insertion ? "index" : "toIndex";
        QJsonObject properties{{"documentId", identifier}, {"expectedRevision", identifier},
                               {indexKey, QJsonObject{{"type", "integer"}}}};
        QStringList required{"documentId", "expectedRevision", indexKey};
        if (!insertion)
        {
            properties.insert("pageId", identifier);
            required.append("pageId");
        }
        else
        {
            properties.insert("background", objectSchema(backgroundProperties()));
        }
        registerCommand(command, objectSchema(properties, required),
                         [this, insertion, copying, indexKey](const QString& id, const QJsonObject& parameters)
        {
            const auto document = requireDocument(id, parameters.value("documentId").toString());
            if (!document)
                return;
            const QUuid revision(parameters.value("expectedRevision").toString());
            if (revision.isNull())
            {
                fail(id, "INVALID_ARGUMENT", "The expected revision is invalid.");
                return;
            }
            if (revision != document->toc()->revision())
            {
                fail(id, "CONTEXT_CHANGED", "The document page order has changed.");
                return;
            }
            const double requestedIndex = parameters.value(indexKey).toDouble();
            const int maximumIndex = document->pageCount() - (insertion || copying ? 0 : 1);
            if (requestedIndex < 0 || requestedIndex > maximumIndex)
            {
                fail(id, "OUT_OF_RANGE", "The target index is outside the document page range.");
                return;
            }
            const int index = static_cast<int>(requestedIndex);
            QUuid pageId(parameters.value("pageId").toString());
            const int from = insertion ? -1 : document->toc()->findUuid(pageId);
            if (!insertion && from < 0)
            {
                fail(id, "NOT_FOUND", "The page does not exist in this document.");
                return;
            }
            if (copying && from == 0)
            {
                fail(id, "PROTECTED_CONTENT", "The first page cannot be copied by this operation.");
                return;
            }
            std::optional<BackgroundRequest> background;
            if (parameters.contains("background") && !parameters.value("background").toObject().isEmpty())
            {
                background = backgroundRequest(id, parameters.value("background").toObject());
                if (!background)
                {
                    return;
                }
            }
            QPointer<UBOpenBoardAPI> guard(this);
            const auto documentIsValid = mScope->documentGuard(document->proxy()->uuid());
            const auto isValid = [guard, documentIsValid] { return guard && !guard->isClosed() && documentIsValid(); };
            UBPageMutationOptions options{revision, UBNativeChange::api(id), isValid};
            if (background)
            {
                // Saved, thumbnailed and announced with its background, like a page added natively.
                options.prepareScene = [request = *background](UBGraphicsScene& scene)
                {
                    scene.setSceneBackground(request.dark.value_or(scene.isDarkBackground()),
                                             request.ruling.value_or(scene.background()));
                    if (request.gridSize)
                    {
                        scene.setBackgroundGridSize(*request.gridSize);
                    }
                };
            }
            bool success;
            QHash<QUuid, QUuid> objectIds;
            if (insertion)
            {
                const auto scene = document->createPage(index, true, true, true, true, options);
                success = static_cast<bool>(scene);
                if (scene)
                    pageId = scene->uuid();
            }
            else if (copying)
            {
                success = document->copyPage(from, document, index, options, &objectIds);
                if (success)
                    pageId = document->toc()->uuid(index);
            }
            else
            {
                success = document->movePage(from, index, options);
            }
            if (!guard)
                return;
            if (!isValid())
            {
                fail(id, "CONTEXT_CHANGED", "The document context expired during the operation.");
                return;
            }
            if (!success)
            {
                fail(id, revision == document->toc()->revision() ? "IO_ERROR" : "CONTEXT_CHANGED",
                     "The page operation could not be committed.");
                return;
            }
            QJsonObject result{{"documentId", document->proxy()->uuid().toString(QUuid::WithoutBraces)},
                               {"pageId", pageId.toString(QUuid::WithoutBraces)},
                               {"index", document->toc()->findUuid(pageId)},
                               {"documentRevision", document->toc()->revision().toString(QUuid::WithoutBraces)}};
            if (copying)
            {
                QJsonObject mapping;
                for (auto it = objectIds.cbegin(); it != objectIds.cend(); ++it)
                    mapping.insert(it.key().toString(QUuid::WithoutBraces), it.value().toString(QUuid::WithoutBraces));
                result.insert("objectIdMap", mapping);
            }
            finish(id, result);
        }, UBAPIProfiles::Internal);
    }

    registerCommand("getPages", documentSchema, [this](const QString& id, const QJsonObject& parameters)
    {
        const auto document = requireDocument(id, parameters.value("documentId").toString());
        if (!document)
            return;
        QJsonArray pages;
        const int count = document->pageCount();
        for (int index = 0; index < count; ++index)
        {
            const QUuid pageId = document->toc()->uuid(index);
            if (pageId.isNull())
            {
                fail(id, "UNAVAILABLE", "A page identity has not been loaded yet.");
                return;
            }
            pages.append(QJsonObject{{"pageId", pageId.toString(QUuid::WithoutBraces)}, {"index", index},
                                     {"canMove", count > 1}, {"canCopy", index > 0}, {"canDelete", index > 0 && count > 1}});
        }
        finish(id, QJsonObject{{"sequence", static_cast<double>(mSequence)},
                              {"documentRevision", document->toc()->revision().toString(QUuid::WithoutBraces)}, {"pages", pages}});
    }, UBAPIProfiles::Internal);

    registerCommand("getPageThumbnail", pageSchema, [this](const QString& id, const QJsonObject& parameters)
    {
        const auto document = requireDocument(id, parameters.value("documentId").toString());
        if (!document)
            return;
        const int index = document->toc()->findUuid(QUuid(parameters.value("pageId").toString()));
        if (index < 0)
        {
            fail(id, "NOT_FOUND", "The page does not exist in this document.");
            return;
        }
        QImageReader reader(document->thumbnailFile(index));
        const QImage image = reader.read();
        QByteArray bytes;
        QBuffer buffer(&bytes);
        if (image.isNull() || !buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
        {
            fail(id, "UNAVAILABLE", "The page thumbnail is not available.");
            return;
        }
        finish(id, QJsonObject{{"url", "data:image/png;base64," + QString::fromLatin1(bytes.toBase64())}});
    }, UBAPIProfiles::Internal);

    registerCommand("goToPage", pageSchema, [this](const QString& id, const QJsonObject& parameters)
    {
        const auto document = requireDocument(id, parameters.value("documentId").toString());
        if (document)
            navigateToPage(id, document, QUuid(parameters.value("pageId").toString()));
    }, UBAPIProfiles::Internal);

    const QJsonObject adjacentSchema = objectSchema({{"documentId", identifier}, {"fromPageId", identifier}},
                                                    {"documentId", "fromPageId"});
    for (const int offset : {-1, 1})
    {
        registerCommand(offset < 0 ? "previousPage" : "nextPage", adjacentSchema,
                        [this, offset](const QString& id, const QJsonObject& parameters)
        {
            const auto document = requireDocument(id, parameters.value("documentId").toString());
            if (!document)
                return;
            const QUuid from(parameters.value("fromPageId").toString());
            const int index = document->toc()->findUuid(from);
            if (index < 0)
            {
                fail(id, "NOT_FOUND", "The source page does not exist in this document.");
                return;
            }
            const auto scene = UBApplication::boardController->activeScene();
            if (!scene || scene->document() != document->proxy() || scene->uuid() != from)
            {
                fail(id, "CONTEXT_CHANGED", "The source page is no longer active.");
                return;
            }
            if (index + offset < 0 || index + offset >= document->pageCount())
            {
                fail(id, "OUT_OF_RANGE", "There is no adjacent page in that direction.");
                return;
            }
            navigateToPage(id, document, document->toc()->uuid(index + offset));
        }, UBAPIProfiles::Internal);
    }
}

void UBOpenBoardAPI::navigateToPage(const QString& requestId, const std::shared_ptr<UBDocument>& document, const QUuid& pageId)
{
    const int index = document->toc()->findUuid(pageId);
    if (index < 0)
    {
        fail(requestId, "NOT_FOUND", "The page does not exist in this document.");
        return;
    }
    const auto pageIsValid = mScope->pageGuard(document->proxy()->uuid(), pageId);
    QPointer<UBOpenBoardAPI> guard(this);
    const auto isValid = [guard, pageIsValid] { return guard && !guard->isClosed() && pageIsValid(); };
    const auto scene = UBApplication::boardController->setActiveDocumentScene(document->proxy(), index, false, false,
                                                                            UBNativeChange::api(requestId), isValid);
    if (!guard)
        return;
    if (!isValid())
    {
        fail(requestId, "CONTEXT_CHANGED", "The page context expired while loading.");
        return;
    }
    if (!scene)
    {
        fail(requestId, "UNAVAILABLE", "The page could not be activated.");
        return;
    }
    const auto active = UBApplication::boardController->activeScene();
    if (active != scene || active->uuid() != pageId)
    {
        fail(requestId, "CONTEXT_CHANGED", "A newer native navigation superseded this request.");
        return;
    }
    finish(requestId, QJsonObject{{"documentId", document->proxy()->uuid().toString(QUuid::WithoutBraces)},
                                 {"pageId", pageId.toString(QUuid::WithoutBraces)},
                                 {"index", document->toc()->findUuid(pageId)}});
}
