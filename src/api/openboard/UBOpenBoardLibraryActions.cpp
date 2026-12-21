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
#include "board/UBBoardController.h"
#include "board/UBFeaturesController.h"
#include "core/UBApplication.h"
#include "domain/UBGraphicsScene.h"
#include "domain/UBItem.h"

#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QMimeDatabase>
#include <QPainter>
#include <QPointer>
#include <QStyleOptionGraphicsItem>
#include <QSvgGenerator>
#include <QSvgRenderer>
#include <QTemporaryDir>
#include <cmath>

void UBOpenBoardAPI::importLibraryResource(const QString& id, const QUrl& source, const QByteArray& bytes,
                                         const QString& name, const QString& categoryId, const QString& persistence)
{
    if (!mScope->isValid()) { fail(id, "CONTEXT_CHANGED", "The work scope is closed."); return; }
    auto* controller = library();
    if (!controller) { fail(id, "UNAVAILABLE", "The library is unavailable."); return; }
    auto temporary = std::make_shared<QTemporaryDir>();
    if (!temporary->isValid()) { fail(id, "IO_ERROR", "A temporary library directory could not be created."); return; }
    const auto resource = controller->importResource(source, bytes, name, categoryId,
        persistence == "session" ? temporary->path() : QString());
    const QUrl url = resource.getFullPath();
    if (url.isEmpty()) { fail(id, "IO_ERROR", "The resource could not be saved in the library."); return; }
    if (persistence == "session") {
        QPointer<UBFeaturesController> guard(controller);
        mScope->onCleanup([guard, url, temporary] { if (guard) guard->forgetResource(url); });
    }
    finish(id, QJsonObject{{"resourceId", UBFeaturesController::resourceId(url)}, {"url", url.toString()},
        {"name", resource.getDisplayName()}, {"categoryId", resource.getVirtualPath()}, {"persistence", persistence}});
}

void UBOpenBoardAPI::registerLibraryActions()
{
    using namespace UBAPIValue;
    const auto retention = enumeration({"session", "user"});
    const auto categories = enumeration({UBFeaturesController::picturesPath, UBFeaturesController::audiosPath,
        UBFeaturesController::moviesPath, UBFeaturesController::appPath});
    if (UBAPIProfiles::Internal.testFlag(hostProfile()))
    {
        QPointer<UBFeaturesController> controller(library());
        QPointer<QObject> owner(this);
        mScope->onCleanup([controller, owner] { if (controller && owner) controller->clearTemporaryFavorites(owner); });
    }
    const auto importResult = objectSchema({{"resourceId", string()}, {"url", string()}, {"name", string()},
        {"categoryId", string()}, {"persistence", string()}},
        {"resourceId", "url", "name", "categoryId", "persistence"});

    registerAction("library.setFavorite", objectSchema({{"resourceId", string()}, {"favorite", boolean()},
        {"persistence", retention}}, {"resourceId", "favorite", "persistence"}), [this](const QString& id, const QJsonObject& args) {
        const QUrl url = resourceUrl(args.value("resourceId").toString());
        auto* controller = library();
        if (url.isEmpty() || !controller) { fail(id, "NOT_FOUND", "The resource does not exist."); return; }
        if (!controller->setFavorite(url, args.value("favorite").toBool(), args.value("persistence") == "session" ? this : nullptr)) {
            fail(id, "IO_ERROR", "The favorite could not be saved."); return;
        }
        finish(id, QJsonObject{{"resourceId", args.value("resourceId")}, {"favorite", controller->isInFavoriteList(url)}});
    },
        objectSchema({{"resourceId", string()}, {"favorite", boolean()}}, {"resourceId", "favorite"}));

    registerAction("library.import", objectSchema({{"url", string()}, {"resourceId", string()}, {"name", string()},
        {"categoryId", categories}, {"persistence", retention}}, {"persistence"}), [this](const QString& id, const QJsonObject& args) {
        if (args.contains("url") && args.contains("resourceId")) { fail(id, "INVALID_ARGUMENT", "Supply one import source."); return; }
        const auto import = [this, id, args](const QUrl& url) {
            fetchResource(id, url, [this, id, args](const QUrl& source, const QByteArray& bytes) {
                QString name = args.value("name").toString(QFileInfo(source.path()).fileName());
                QString category = args.value("categoryId").toString();
                QUrl prepared = source;
                QString expanded;
                const QString mime = QMimeDatabase().mimeTypeForFileNameAndData(source.path(), bytes).name();
                if (QFileInfo(source.toLocalFile()).isDir() || source.path().endsWith(".wgt", Qt::CaseInsensitive)) {
                    if (!source.isLocalFile() || !QFileInfo(source.toLocalFile()).isDir()) {
                        expanded = UBBoardController::expandWidgetToTempDir(bytes).toLocalFile();
                        prepared = QUrl::fromLocalFile(expanded);
                    }
                    if (!QFileInfo(QDir(prepared.toLocalFile()).filePath("config.xml")).isFile()) {
                        if (!expanded.isEmpty()) QDir(expanded).removeRecursively();
                        fail(id, "INVALID_ARGUMENT", "The widget package is invalid."); return;
                    }
                    if (!name.endsWith(".wgt", Qt::CaseInsensitive)) name += ".wgt";
                    if (category.isEmpty()) category = UBFeaturesController::appPath;
                } else if (mime.startsWith("image/")) {
                    if (mime == "image/svg+xml") {
                        QSvgRenderer renderer(bytes);
                        if (!renderer.isValid()) { fail(id, "INVALID_ARGUMENT", "The SVG image is invalid."); return; }
                    } else if (QImage::fromData(bytes).isNull()) {
                        fail(id, "INVALID_ARGUMENT", "The image is invalid."); return;
                    }
                    if (category.isEmpty()) category = UBFeaturesController::picturesPath;
                } else if (mime.startsWith("audio/")) {
                    if (category.isEmpty()) category = UBFeaturesController::audiosPath;
                } else if (mime.startsWith("video/")) {
                    if (category.isEmpty()) category = UBFeaturesController::moviesPath;
                } else { fail(id, "UNSUPPORTED", "Use an image, audio, video or W3C widget resource."); return; }
                importLibraryResource(id, prepared, bytes, name, category, args.value("persistence").toString());
                if (!expanded.isEmpty()) QDir(expanded).removeRecursively();
            });
        };
        if (!args.contains("url") && !args.contains("resourceId"))
            selectFile(id, false, tr("Library resources (*)"), [import](const QString& file) { import(QUrl::fromLocalFile(file)); });
        else {
            const QUrl url = args.contains("resourceId") ? resourceUrl(args.value("resourceId").toString()) : QUrl(args.value("url").toString());
            if (url.isEmpty()) { fail(id, "NOT_FOUND", "The source resource does not exist."); return; }
            import(url);
        }
    },
        importResult);

    registerAction("library.saveObject", objectSchema({{"documentId", string()}, {"pageId", string()}, {"objectId", string()},
        {"name", string()}, {"persistence", retention}}, {"documentId", "pageId", "objectId", "name", "persistence"}),
        [this](const QString& id, const QJsonObject& args) {
        const auto scene = requireScene(id, args.value("documentId").toString(), args.value("pageId").toString());
        if (!scene) return;
        QGraphicsItem* source = requireObject(id, scene, args.value("objectId").toString());
        if (!source) return;
        const QRectF bounds = source->sceneBoundingRect();
        if (bounds.isEmpty() || bounds.width() > 1000000 || bounds.height() > 1000000) {
            fail(id, "UNSUPPORTED", "This object has no exportable frame."); return;
        }
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        QSvgGenerator generator;
        generator.setOutputDevice(&buffer);
        generator.setViewBox(QRectF(0, 0, std::ceil(bounds.width()), std::ceil(bounds.height())));
        QPainter painter;
        if (!painter.begin(&generator)) { fail(id, "IO_ERROR", "The object image could not be prepared."); return; }
        QStyleOptionGraphicsItem option;
        // Render only this object and its content, excluding selection handles and neighbors.
        for (QGraphicsItem* item : scene->items(Qt::AscendingOrder)) {
            if (!dynamic_cast<UBItem*>(item) || !item->isVisible() || (item != source && !source->isAncestorOf(item))) continue;
            painter.save();
            painter.setWorldTransform(item->sceneTransform() * QTransform::fromTranslate(-bounds.x(), -bounds.y()));
            painter.setOpacity(item->effectiveOpacity());
            item->paint(&painter, &option);
            painter.restore();
        }
        if (!painter.end() || bytes.isEmpty()) { fail(id, "IO_ERROR", "The object image could not be rendered."); return; }
        QString name = args.value("name").toString();
        if (!name.endsWith(".svg", Qt::CaseInsensitive)) name += ".svg";
        importLibraryResource(id, {}, bytes, name, UBFeaturesController::picturesPath, args.value("persistence").toString());
    },
        importResult);

    registerAction("library.showMetadata",
                   objectSchema({{"metadata", QJsonObject{{"type", "object"}, {"additionalProperties", true}}}}, {"metadata"}),
                   [this](const QString& id, const QJsonObject& args)
    {
        const QJsonObject metaObj = args.value("metadata").toObject();
        if (metaObj.isEmpty() || metaObj.size() > 64)
        {
            fail(id, "INVALID_ARGUMENT", "Metadata must contain between 1 and 64 string entries.");
            return;
        }
        QMap<QString, QString> metadata;
        for (auto it = metaObj.constBegin(); it != metaObj.constEnd(); ++it)
        {
            if (it.key().isEmpty() || !it.value().isString())
            {
                fail(id, "INVALID_ARGUMENT", "Metadata keys must be non-empty and values must be strings.");
                return;
            }
            metadata.insert(it.key(), it.value().toString());
        }
        if (!UBApplication::boardController)
        {
            fail(id, "UNAVAILABLE", "The board controller is unavailable.");
            return;
        }
        UBApplication::boardController->displayMetaData(metadata);
        finish(id, QJsonObject{{"shown", true}});
    },
    objectSchema({{"shown", boolean()}}, {"shown"}),
    {},
    UBAPIProfiles::Metadata);
}
