/*
 * Copyright (C) 2015-2026 Département de l'Instruction Publique (DIP-SEM)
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

#include <QApplication>
#include <QDir>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsSceneDragDropEvent>
#include <QGraphicsView>
#include <QJsonArray>
#include <QMimeData>
#include <QSaveFile>
#include <QUrl>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cmath>

#include "board/UBBoardController.h"
#include "core/UB.h"
#include "core/UBApplication.h"
#include "core/UBDownloadManager.h"
#include "domain/UBGraphicsScene.h"
#include "domain/UBGraphicsWidgetItem.h"
#include "domain/UBWebEngineView.h"
#include "frameworks/UBFileSystemUtils.h"

namespace
{
    constexpr int MaximumWidgetDataBytes = 2 * 1024 * 1024;
    constexpr int MaximumWidgetKeyLength = 256;
    constexpr int MaximumWidgetEntriesPerCall = 128;
    constexpr int MaximumNotificationLength = 1024;
    constexpr double MaximumWidgetDimension = 16384.0;
    const QString ObjectsSubdir = QStringLiteral("objects");
    const QString DropMimeType = QStringLiteral("text/plain");

    bool isSupportedDropMimeType(const QString& mimeType)
    {
        return mimeType.startsWith(QLatin1String("image"), Qt::CaseInsensitive)
               || mimeType.startsWith(QLatin1String("audio"), Qt::CaseInsensitive)
               || mimeType.startsWith(QLatin1String("video"), Qt::CaseInsensitive);
    }

    QRect clampWebPageArea(const UBWebEngineView* webView, qreal x, qreal y, qreal width, qreal height)
    {
        if (!webView || !qIsFinite(x) || !qIsFinite(y) || !qIsFinite(width) || !qIsFinite(height)
            || width <= 0.0 || height <= 0.0)
        {
            return {};
        }

        // Clamp in floating point before integer conversion to prevent overflow.
        const QRectF clamped = QRectF(x, y, width, height).intersected(QRectF(webView->rect()));
        if (clamped.isEmpty())
        {
            return {};
        }

        return clamped.toAlignedRect();
    }

    QString buildDropMimeXml(bool ready, const QString& mimeType, const QString& relativePath)
    {
        QString xml;
        QXmlStreamWriter writer(&xml);
        writer.setAutoFormatting(true);
        writer.writeStartDocument();
        writer.writeStartElement(QStringLiteral("mimedata"));
        writer.writeTextElement(QStringLiteral("ready"), ready ? QStringLiteral("true") : QStringLiteral("false"));
        if (ready)
        {
            if (!mimeType.isEmpty())
            {
                writer.writeTextElement(QStringLiteral("type"), mimeType);
            }
            if (!relativePath.isEmpty())
            {
                writer.writeTextElement(QStringLiteral("path"), relativePath);
            }
        }
        writer.writeEndElement();
        writer.writeEndDocument();
        return xml;
    }

    /**
     * @brief Resolve a widget-relative file path strictly inside the widget's own directory.
     *
     * Rejects absolute paths, drive prefixes, backslashes, NUL bytes, parent traversal,
     * symlinks anywhere along the path, directories, and core widget package entrypoints.
     */
    QString canonicalWidgetRoot(const UBGraphicsWidgetItem* widget)
    {
        if (!widget)
        {
            return {};
        }
        const QString ownFolder = widget->getOwnFolder().toLocalFile();
        if (ownFolder.isEmpty())
        {
            return {};
        }
        const QFileInfo rootInfo(ownFolder);
        const QString canonicalRoot = rootInfo.canonicalFilePath();
        if (rootInfo.isSymLink() || canonicalRoot.isEmpty() || !rootInfo.isDir())
        {
            return {};
        }
        return canonicalRoot;
    }

    QString resolveSafeWidgetFile(const UBGraphicsWidgetItem* widget, const QString& relativePath)
    {
        if (!widget || relativePath.isEmpty() || relativePath.contains(QChar::Null)
            || relativePath.contains(QLatin1Char('\\')) || relativePath.contains(QLatin1Char(':'))
            || relativePath.startsWith(QLatin1Char('/')))
        {
            return {};
        }

        const QStringList segments = relativePath.split(QLatin1Char('/'), UB::SplitBehavior::KeepEmptyParts);
        for (const QString& segment : segments)
        {
            if (segment.isEmpty() || segment == QLatin1String(".") || segment == QLatin1String(".."))
            {
                return {};
            }
        }

        const QString canonicalRoot = canonicalWidgetRoot(widget);
        if (canonicalRoot.isEmpty())
        {
            return {};
        }

        // Protect package metadata and main HTML entrypoint from accidental deletion.
        if (relativePath.compare(QLatin1String("config.xml"), Qt::CaseInsensitive) == 0
            || (!widget->mainHtmlFileName().isEmpty()
                && relativePath.compare(widget->mainHtmlFileName(), Qt::CaseInsensitive) == 0))
        {
            return {};
        }

        // Verify no intermediate component or target itself is a symbolic link.
        QString walk = canonicalRoot;
        for (const QString& segment : segments)
        {
            walk += QLatin1Char('/') + segment;
            if (QFileInfo(walk).isSymLink())
            {
                return {};
            }
        }

        const QFileInfo targetInfo(walk);
        if (!targetInfo.exists() || !targetInfo.isFile())
        {
            return {};
        }

        const QString canonicalTarget = targetInfo.canonicalFilePath();
        if (canonicalTarget.isEmpty() || !canonicalTarget.startsWith(canonicalRoot + QLatin1Char('/')))
        {
            return {};
        }

        return canonicalTarget;
    }

    bool widgetObjectsDirectory(const UBGraphicsWidgetItem* widget, QString& directory)
    {
        const QString canonicalRoot = canonicalWidgetRoot(widget);
        if (canonicalRoot.isEmpty())
        {
            return false;
        }
        const QString objectsPath = canonicalRoot + QLatin1Char('/') + ObjectsSubdir;
        QFileInfo objectsInfo(objectsPath);
        if (!objectsInfo.exists())
        {
            if (!QDir(canonicalRoot).mkdir(ObjectsSubdir))
            {
                objectsInfo.refresh();
                if (!objectsInfo.exists())
                {
                    return false;
                }
            }
            objectsInfo.refresh();
        }
        const QString canonicalObjects = objectsInfo.canonicalFilePath();
        if (objectsInfo.isSymLink() || canonicalObjects != objectsPath || !objectsInfo.isDir())
        {
            return false;
        }
        directory = canonicalObjects;
        return true;
    }

    bool widgetDropDestination(const UBGraphicsWidgetItem* widget, const QString& extension,
                               QString& relativePath, QString& destination)
    {
        if (extension.isEmpty() || extension.size() > 16
            || !std::all_of(extension.cbegin(), extension.cend(), [](QChar character)
            {
                return character.isLetterOrNumber();
            }))
        {
            return false;
        }
        QString objectsPath;
        if (!widgetObjectsDirectory(widget, objectsPath))
        {
            return false;
        }
        const QString fileName = QUuid::createUuid().toString(QUuid::WithoutBraces) + QLatin1Char('.') + extension;
        destination = objectsPath + QLatin1Char('/') + fileName;
        const QFileInfo destinationInfo(destination);
        if (destinationInfo.exists() || destinationInfo.isSymLink()
            || destinationInfo.absolutePath() != objectsPath)
        {
            return false;
        }
        relativePath = ObjectsSubdir + QLatin1Char('/') + fileName;
        return true;
    }

    bool copyWidgetFileAtomically(const QString& source, const QString& destination)
    {
        QFile input(source);
        QSaveFile output(destination);
        if (!input.open(QIODevice::ReadOnly) || !output.open(QIODevice::WriteOnly))
        {
            return false;
        }
        while (!input.atEnd())
        {
            const QByteArray block = input.read(64 * 1024);
            if (block.isEmpty() || output.write(block) != block.size())
            {
                output.cancelWriting();
                return false;
            }
        }
        return input.error() == QFileDevice::NoError && output.commit();
    }
}

void UBOpenBoardAPI::setWidgetHost(UBAPIWidgetHost host)
{
    mWidgetHost = std::move(host);

    if (mWidgetHost.webView)
    {
        QPointer<UBWebEngineView> webView = mWidgetHost.webView;
        mScope->onCleanup([webView]
        {
            if (webView)
            {
                webView->hideWebPage();
            }
        });
    }
}

QJsonObject UBOpenBoardAPI::widgetContext() const
{
    const auto* widget = mWidgetHost.widgetItem.data();
    if (!widget)
    {
        return {};
    }

    const auto* w3c = dynamic_cast<const UBGraphicsW3CWidgetItem*>(widget);
    const UBGraphicsW3CWidgetItem::Metadata meta = w3c ? w3c->metadatas() : UBGraphicsW3CWidgetItem::Metadata{};
    const QSize nominal = widget->nominalSize();
    const auto scene = const_cast<UBGraphicsWidgetItem*>(widget)->scene();

    return {
        {"widgetId", widget->uuid().toString(QUuid::WithoutBraces)},
        {"id", meta.id},
        {"name", meta.name},
        {"version", meta.version},
        {"description", meta.description},
        {"author", meta.author},
        {"authorEmail", meta.authorEmail},
        {"authorHref", meta.authorHref},
        {"width", nominal.width()},
        {"height", nominal.height()},
        {"placement", mWidgetHost.placement.isEmpty() ? QStringLiteral("page") : mWidgetHost.placement},
        {"pageId", scene ? QJsonValue(scene->uuid().toString(QUuid::WithoutBraces)) : QJsonValue(QJsonValue::Null)}
    };
}

QJsonObject UBOpenBoardAPI::widgetData() const
{
    const auto* widget = mWidgetHost.widgetItem.data();
    if (!widget)
    {
        return {};
    }

    QJsonObject entries;
    const QMap<QString, QString> prefs = widget->preferences();
    for (auto it = prefs.constBegin(); it != prefs.constEnd(); ++it)
    {
        entries.insert(it.key(), it.value());
    }
    return entries;
}

QJsonObject UBOpenBoardAPI::buildLegacyPreload() const
{
    const QJsonObject currentSettings = settings();
    const bool hasWidget = !mWidgetHost.widgetItem.isNull();
    QJsonObject preload{
        {"language", currentSettings.value("language").toString()},
        {"theme", currentSettings.value("theme").toString()},
        {"hasWidget", hasWidget},
        {"allowWebOverlay", UBAPIProfiles::WebOverlay.testFlag(hostProfile())}
    };
    if (hasWidget)
    {
        preload.insert("widgetContext", widgetContext());
        preload.insert("widgetData", widgetData());
        preload.insert("widgetRootUrl", mWidgetHost.widgetItem->getOwnFolder().toString());
    }
    return preload;
}

void UBOpenBoardAPI::notifyWidgetEntered()
{
    if (!mWidgetHost.widgetItem)
    {
        return;
    }

    publish(QStringLiteral("widgetEntered"),
            {{"widgetId", mWidgetHost.widgetItem->uuid().toString(QUuid::WithoutBraces)}},
            UBNativeChange::user());
}

void UBOpenBoardAPI::notifyWidgetLeft()
{
    if (!mWidgetHost.widgetItem)
    {
        return;
    }

    publish(QStringLiteral("widgetLeft"),
            {{"widgetId", mWidgetHost.widgetItem->uuid().toString(QUuid::WithoutBraces)}},
            UBNativeChange::user());
}

void UBOpenBoardAPI::notifyWidgetRemoving()
{
    if (!mWidgetHost.widgetItem)
    {
        return;
    }

    publish(QStringLiteral("widgetRemoving"),
            {{"widgetId", mWidgetHost.widgetItem->uuid().toString(QUuid::WithoutBraces)}},
            UBNativeChange::user());
}

bool UBOpenBoardAPI::isDropableWidgetData(const QMimeData* mimeData) const
{
    if (!mimeData)
    {
        return false;
    }

    QString fileName;
    if (mimeData->hasHtml())
    {
        fileName = UBApplication::urlFromHtml(mimeData->html());
        if (fileName.isEmpty())
        {
            return false;
        }
    }
    else if (mimeData->hasUrls() && !mimeData->urls().isEmpty())
    {
        fileName = mimeData->urls().constFirst().toLocalFile();
        if (fileName.isEmpty())
        {
            return false;
        }
    }

    return isSupportedDropMimeType(UBFileSystemUtils::mimeTypeFromFileName(fileName));
}

bool UBOpenBoardAPI::processWidgetDropEvent(QGraphicsSceneDragDropEvent* event)
{
    if (!mWidgetProcessFileDrop || !event || !mWidgetHost.widgetItem)
    {
        return false;
    }

    const QMimeData* mimeData = event->mimeData();
    if (!mimeData)
    {
        return false;
    }

    const QString ownFolder = mWidgetHost.widgetItem->getOwnFolder().toLocalFile();
    if (ownFolder.isEmpty())
    {
        return false;
    }

    QString relativePath;
    QString contentType;
    bool ready = false;
    auto* dropMimeData = new QMimeData();

    if (mimeData->hasHtml())
    {
        const QString url = UBApplication::urlFromHtml(mimeData->html());
        if (!url.isEmpty())
        {
            sDownloadFileDesc desc;
            desc.dest = sDownloadFileDesc::graphicsWidget;
            desc.modal = true;
            desc.srcUrl = url;
            desc.currentSize = 0;
            desc.name = QFileInfo(url).fileName();
            desc.totalSize = 0;
            desc.dropPoint = event->pos().toPoint();
            desc.dropActions = event->possibleActions();
            desc.dropMouseButtons = event->buttons();
            desc.dropModifiers = event->modifiers();
            mWidgetDownloadIds.append(UBDownloadManager::downloadManager()->addFileToDownload(desc));
        }
    }
    else if (mimeData->hasUrls() && !mimeData->urls().isEmpty())
    {
        const QUrl curUrl = mimeData->urls().constFirst();
        if (curUrl.isLocalFile() && curUrl.host().isEmpty())
        {
            const QString fileName = curUrl.toLocalFile();
            const QString extension = UBFileSystemUtils::extension(fileName);
            contentType = UBFileSystemUtils::mimeTypeFromFileName(fileName);

            if (isSupportedDropMimeType(contentType))
            {
                QString rel;
                QString destPath;
                if (!widgetDropDestination(mWidgetHost.widgetItem, extension, rel, destPath)
                    || !copyWidgetFileAtomically(fileName, destPath))
                {
                    delete dropMimeData;
                    return false;
                }
                relativePath = rel;
                ready = true;
            }
        }
    }

    const QString mimeXml = buildDropMimeXml(ready, contentType, relativePath);
    dropMimeData->setData(DropMimeType, mimeXml.toUtf8());
    event->setMimeData(dropMimeData);

    publish(QStringLiteral("widgetDropped"),
            {{"widgetId", mWidgetHost.widgetItem->uuid().toString(QUuid::WithoutBraces)},
             {"ready", ready},
             {"mimeType", contentType},
             {"path", relativePath},
             {"xml", mimeXml}},
            UBNativeChange::user());
    return true;
}

void UBOpenBoardAPI::onWidgetDownloadFinished(bool success, sDownloadFileDesc desc, QByteArray data)
{
    if (!mWidgetDownloadIds.contains(desc.id))
    {
        return;
    }
    mWidgetDownloadIds.removeAll(desc.id);

    if (!success || isClosed() || !mWidgetHost.widgetItem)
    {
        return;
    }

    const QString contentType = desc.contentTypeHeader;
    if (!isSupportedDropMimeType(contentType))
    {
        return;
    }

    const QString ownFolder = mWidgetHost.widgetItem->getOwnFolder().toLocalFile();
    if (ownFolder.isEmpty())
    {
        return;
    }

    const QString extension = UBFileSystemUtils::fileExtensionFromMimeType(contentType);
    QString relativePath;
    QString destPath;
    if (!widgetDropDestination(mWidgetHost.widgetItem, extension, relativePath, destPath)
        || !UBFileSystemUtils::writeFileAtomically(destPath, data))
    {
        return;
    }

    const QString mimeXml = buildDropMimeXml(true, contentType, relativePath);
    publish(QStringLiteral("widgetDropped"),
            {{"widgetId", mWidgetHost.widgetItem->uuid().toString(QUuid::WithoutBraces)},
             {"ready", true},
             {"mimeType", contentType},
             {"path", relativePath},
             {"xml", mimeXml}},
            UBNativeChange::user());

    const auto scene = mWidgetHost.widgetItem->scene();
    if (!scene || scene->views().isEmpty())
    {
        return;
    }

    QGraphicsView* view = scene->views().constFirst();
    const QPointF dropPoint(mWidgetHost.widgetItem->mapFromScene(view->mapToScene(desc.dropPoint)));

    QMimeData dropMimeData;
    dropMimeData.setData(DropMimeType, mimeXml.toUtf8());

#if (QT_VERSION >= QT_VERSION_CHECK(6, 12, 0))
    QDragMoveEvent pseudoMove(dropPoint, desc.dropActions, &dropMimeData, desc.dropMouseButtons, desc.dropModifiers);
#else
    QDragMoveEvent pseudoMove(dropPoint.toPoint(), desc.dropActions, &dropMimeData, desc.dropMouseButtons, desc.dropModifiers);
#endif
    QApplication::sendEvent(mWidgetHost.widgetItem.data(), &pseudoMove);

    QDropEvent readyEvent(dropPoint, desc.dropActions, &dropMimeData, desc.dropMouseButtons, desc.dropModifiers);
    QApplication::sendEvent(mWidgetHost.widgetItem.data(), &readyEvent);
    readyEvent.acceptProposedAction();
}

void UBOpenBoardAPI::registerWidgetCommands()
{
    using namespace UBAPIValue;

    if (UBAPIProfiles::WidgetCapable.testFlag(hostProfile()))
    {
        if (auto* downloads = UBDownloadManager::downloadManager())
        {
            connect(downloads,
                    QOverload<bool, sDownloadFileDesc, QByteArray>::of(&UBDownloadManager::downloadFinished),
                    this, &UBOpenBoardAPI::onWidgetDownloadFinished);
        }
    }

    registerCommand("getWidgetContext", objectSchema(),
                    [this](const QString& id, const QJsonObject&)
    {
        if (!mWidgetHost.widgetItem)
        {
            fail(id, "UNAVAILABLE", "No widget item is bound to this API connection.");
            return;
        }
        finish(id, widgetContext());
    }, UBAPIProfiles::WidgetCapable);

    registerCommand("getWidgetData", objectSchema({{"key", string()}}),
                    [this](const QString& id, const QJsonObject& args)
    {
        const auto* widget = mWidgetHost.widgetItem.data();
        if (!widget)
        {
            fail(id, "UNAVAILABLE", "No widget item is bound to this API connection.");
            return;
        }
        if (args.contains("key"))
        {
            const QString key = args.value("key").toString();
            const QMap<QString, QString> prefs = widget->preferences();
            const bool exists = prefs.contains(key);
            finish(id, QJsonObject{
                {"key", key},
                {"exists", exists},
                {"value", exists ? QJsonValue(prefs.value(key)) : QJsonValue(QJsonValue::Null)}
            });
            return;
        }
        const QJsonObject entries = widgetData();
        finish(id, QJsonObject{{"entries", entries}, {"keys", QJsonArray::fromStringList(entries.keys())}});
    }, UBAPIProfiles::WidgetCapable);

    QJsonObject nullableString{{"type", "string"}, {"nullable", true}};
    QJsonObject entriesSchema{{"type", "object"}, {"additionalProperties", true}};
    registerCommand("setWidgetData",
                    objectSchema({{"key", string()}, {"value", nullableString}, {"entries", entriesSchema}}),
                    [this](const QString& id, const QJsonObject& args)
    {
        auto* widget = mWidgetHost.widgetItem.data();
        if (!widget)
        {
            fail(id, "UNAVAILABLE", "No widget item is bound to this API connection.");
            return;
        }

        const bool hasSingle = args.contains("key");
        const bool hasEntries = args.contains("entries");
        if (hasSingle == hasEntries || (hasSingle && !args.contains("value")))
        {
            fail(id, "INVALID_ARGUMENT", "Supply either { key, value } or { entries }.");
            return;
        }

        QMap<QString, QJsonValue> updates;
        if (hasSingle)
        {
            updates.insert(args.value("key").toString(), args.value("value"));
        }
        else
        {
            const QJsonObject map = args.value("entries").toObject();
            if (map.isEmpty() || map.size() > MaximumWidgetEntriesPerCall)
            {
                fail(id, "INVALID_ARGUMENT", "Entries must contain between 1 and 128 keys.");
                return;
            }
            for (auto it = map.constBegin(); it != map.constEnd(); ++it)
            {
                updates.insert(it.key(), it.value());
            }
        }

        for (auto it = updates.constBegin(); it != updates.constEnd(); ++it)
        {
            if (it.key().isEmpty() || it.key().size() > MaximumWidgetKeyLength)
            {
                fail(id, "INVALID_ARGUMENT", "Widget data keys must be non-empty and at most 256 characters.");
                return;
            }
            if (!it.value().isNull() && !it.value().isString())
            {
                fail(id, "INVALID_ARGUMENT", "Widget data values must be strings or null.");
                return;
            }
        }

        QJsonArray updatedKeys;
        for (auto it = updates.constBegin(); it != updates.constEnd(); ++it)
        {
            if (it.value().isNull())
            {
                widget->removePreference(it.key());
                if (const auto scene = widget->scene())
                {
                    scene->setModified(true);
                }
            }
            else
            {
                widget->setPreference(it.key(), it.value().toString());
            }
            updatedKeys.append(it.key());
        }
        finish(id, QJsonObject{{"keys", updatedKeys}});
    }, UBAPIProfiles::WidgetCapable, MaximumWidgetDataBytes);

    registerCommand("setWidgetDropEnabled",
                    objectSchema({{"enabled", boolean()}, {"processFileDrop", boolean()}}, {"enabled"}),
                    [this](const QString& id, const QJsonObject& args)
    {
        if (!mWidgetHost.widgetItem && !mWidgetHost.webView)
        {
            fail(id, "UNAVAILABLE", "No widget host is bound to this API connection.");
            return;
        }
        const bool enabled = args.value("enabled").toBool();
        const bool processFileDrop = args.value("processFileDrop").toBool(false);
        if (mWidgetHost.widgetItem)
        {
            mWidgetHost.widgetItem->setAcceptDrops(enabled);
        }
        if (mWidgetHost.webView)
        {
            mWidgetHost.webView->setAcceptDrops(enabled);
        }
        mWidgetProcessFileDrop = processFileDrop;
        finish(id, QJsonObject{{"enabled", enabled}, {"processFileDrop", processFileDrop}});
    }, UBAPIProfiles::WidgetCapable);

    registerCommand("removeWidgetFile", objectSchema({{"path", string()}}, {"path"}),
                    [this](const QString& id, const QJsonObject& args)
    {
        const auto* widget = mWidgetHost.widgetItem.data();
        if (!widget)
        {
            fail(id, "UNAVAILABLE", "No widget item is bound to this API connection.");
            return;
        }
        const QString relativePath = args.value("path").toString();
        const QString resolved = resolveSafeWidgetFile(widget, relativePath);
        if (resolved.isEmpty())
        {
            fail(id, "INVALID_ARGUMENT", "The path must refer to an existing regular file inside the widget folder.");
            return;
        }
        if (!QFile::remove(resolved))
        {
            fail(id, "IO_ERROR", "The widget file could not be removed.");
            return;
        }
        finish(id, QJsonObject{{"path", relativePath}, {"removed", true}});
    }, UBAPIProfiles::WidgetCapable);

    registerCommand("resizeWidget",
                    objectSchema({{"width", number()}, {"height", number()}}, {"width", "height"}),
                    [this](const QString& id, const QJsonObject& args)
    {
        if (!mWidgetHost.widgetItem && !mWidgetHost.resizeHost)
        {
            fail(id, "UNAVAILABLE", "No widget host is bound to this API connection.");
            return;
        }
        const double width = args.value("width").toDouble();
        const double height = args.value("height").toDouble();
        if (!std::isfinite(width) || !std::isfinite(height)
            || width < 1.0 || height < 1.0
            || width > MaximumWidgetDimension || height > MaximumWidgetDimension)
        {
            fail(id, "INVALID_ARGUMENT", "Supply positive, bounded widget dimensions.");
            return;
        }

        const QSizeF targetSize(width, height);
        if (mWidgetHost.resizeHost)
        {
            mWidgetHost.resizeHost(targetSize);
        }
        else if (mWidgetHost.widgetItem)
        {
            mWidgetHost.widgetItem->resize(targetSize);
        }
        finish(id, QJsonObject{{"width", width}, {"height", height}});
    }, UBAPIProfiles::WidgetCapable);

    registerCommand("showNotification",
                    objectSchema({{"message", string()}, {"sticky", boolean()}}, {"message"}),
                    [this](const QString& id, const QJsonObject& args)
    {
        const QString message = args.value("message").toString();
        if (message.size() > MaximumNotificationLength)
        {
            fail(id, "INVALID_ARGUMENT", "Notification message exceeds maximum length.");
            return;
        }
        const bool sticky = args.value("sticky").toBool(false);
        if (UBApplication::boardController)
        {
            UBApplication::boardController->showMessage(message, sticky);
        }
        else
        {
            UBApplication::showMessage(message, sticky);
        }
        finish(id, QJsonObject{{"shown", true}});
    }, UBAPIProfiles::All);
}

void UBOpenBoardAPI::registerWidgetActions()
{
    using namespace UBAPIValue;

    const auto areaSchema = objectSchema(
        {{"x", number()}, {"y", number()}, {"width", number()}, {"height", number()}},
        {"x", "y", "width", "height"});

    registerAction("web.show",
                   objectSchema({{"url", string()}, {"area", areaSchema}}, {"area"}),
                   [this](const QString& id, const QJsonObject& args)
    {
        auto* view = mWidgetHost.webView.data();
        if (!view)
        {
            fail(id, "UNAVAILABLE", "No web view is bound to this API connection.");
            return;
        }

        const QJsonObject areaObj = args.value("area").toObject();
        const QRect area = clampWebPageArea(view,
                                            areaObj.value("x").toDouble(),
                                            areaObj.value("y").toDouble(),
                                            areaObj.value("width").toDouble(),
                                            areaObj.value("height").toDouble());
        if (area.isEmpty())
        {
            fail(id, "INVALID_ARGUMENT", "The overlay area must be finite, non-empty, and intersect the widget view.");
            return;
        }

        if (args.contains("url"))
        {
            const QUrl webUrl(args.value("url").toString());
            // Accept only HTTP/HTTPS pages with a host: never local files or javascript: URLs.
            if (!webUrl.isValid() || webUrl.host().isEmpty()
                || (webUrl.scheme() != QLatin1String("http") && webUrl.scheme() != QLatin1String("https")))
            {
                fail(id, "INVALID_ARGUMENT", "Only http and https URLs with a host are allowed.");
                return;
            }
            if (!view->showWebPage(webUrl, area))
            {
                fail(id, "UNAVAILABLE", "The web overlay could not be shown.");
                return;
            }
            finish(id, QJsonObject{
                {"shown", true},
                {"url", webUrl.toString()},
                {"area", QJsonObject{{"x", area.x()}, {"y", area.y()}, {"width", area.width()}, {"height", area.height()}}}
            });
            return;
        }

        // Omitting url updates the overlay geometry without reloading the page.
        if (!view->setWebPageArea(area))
        {
            fail(id, "UNAVAILABLE", "No active web overlay to resize.");
            return;
        }
        finish(id, QJsonObject{
            {"shown", true},
            {"area", QJsonObject{{"x", area.x()}, {"y", area.y()}, {"width", area.width()}, {"height", area.height()}}}
        });
    },
    objectSchema({{"shown", boolean()}, {"url", string()}, {"area", areaSchema}}, {"shown", "area"}),
    [this]() -> QJsonObject
    {
        const bool available = !mWidgetHost.webView.isNull();
        return {{"supported", true}, {"available", available},
                {"reason", available ? QString() : QStringLiteral("No widget web view is bound.")}};
    },
    UBAPIProfiles::WebOverlay);

    registerAction("web.hide", objectSchema(),
                   [this](const QString& id, const QJsonObject&)
    {
        auto* view = mWidgetHost.webView.data();
        if (!view)
        {
            fail(id, "UNAVAILABLE", "No web view is bound to this API connection.");
            return;
        }
        view->hideWebPage();
        finish(id, QJsonObject{{"hidden", true}});
    },
    objectSchema({{"hidden", boolean()}}, {"hidden"}),
    [this]() -> QJsonObject
    {
        const bool available = !mWidgetHost.webView.isNull();
        return {{"supported", true}, {"available", available},
                {"reason", available ? QString() : QStringLiteral("No widget web view is bound.")}};
    },
    UBAPIProfiles::WebOverlay);
}
