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
#include "api/core/UBAPIObjectObserver.h"
#include "api/core/UBAPIValue.h"
#include "api/core/UBAPIWorkScope.h"
#include "board/UBBoardController.h"
#include "board/UBBoardPaletteManager.h"
#include "board/UBFeaturesController.h"
#include "core/UB.h"
#include "core/UBApplication.h"
#include "core/UBNativeChange.h"
#include "core/UBPersistenceManager.h"
#include "core/UBSettings.h"
#include "document/UBDocument.h"
#include "document/UBDocumentProxy.h"
#include "domain/UBGraphicsMediaItem.h"
#include "domain/UBGraphicsPixmapItem.h"
#include "domain/UBGraphicsScene.h"
#include "domain/UBGraphicsSvgItem.h"
#include "domain/UBGraphicsWidgetItem.h"
#include "domain/UBSceneContentChange.h"
#include "frameworks/UBFileSystemUtils.h"
#include "gui/UBFeaturesWidget.h"

#include <QBuffer>
#include <QDir>
#include <QImageReader>
#include <QJsonDocument>
#include <QMimeDatabase>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QSvgRenderer>
#include <QTimer>
#include <QUndoStack>
#include <QVector>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

namespace {
constexpr qint64 maximumBytes = 64 * 1024 * 1024;
constexpr int maximumAddObjectParametersBytes = 8 * 1024 * 1024;
constexpr int maximumWidgetDataBytes = 2 * 1024 * 1024;
constexpr int maximumWidgetDataEntries = 128;
constexpr int maximumWidgetKeyLength = 256;
constexpr int maximumBatchObjects = 128;

QString resourceId(const QUrl& url)
{
    return UBFeaturesController::resourceId(url);
}

// Preparation owns only newly created assets. Shared document assets are never removed.
struct PreparedItem {
    std::unique_ptr<QGraphicsItem> item;
    QStringList files;
    bool committed = false;
    ~PreparedItem()
    {
        item.reset();
        if (!committed)
            for (const QString& file : files)
                if (QFileInfo(file).isDir()) QDir(file).removeRecursively(); else QFile::remove(file);
    }

    bool write(const QString& path, const QByteArray& bytes)
    {
        const QFileInfo info(path);
        if (info.isSymLink() || QFileInfo(info.absolutePath()).isSymLink()) return false;
        if (info.exists()) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) && file.readAll() == bytes && file.error() == QFile::NoError;
        }
        if (!QDir().mkpath(info.absolutePath())) return false;
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) return false;
        files.append(path);
        return true;
    }
};

bool parseWidgetData(const QJsonObject& args, bool& hasWidgetData, QMap<QString, QString>& out,
                     QString& errorCode, QString& errorMessage)
{
    hasWidgetData = args.contains("widgetData");
    out.clear();
    if (!hasWidgetData)
    {
        return true;
    }
    const QJsonObject data = args.value("widgetData").toObject();
    if (data.size() > maximumWidgetDataEntries
        || QJsonDocument(data).toJson(QJsonDocument::Compact).size() > maximumWidgetDataBytes)
    {
        errorCode = "INVALID_ARGUMENT";
        errorMessage = "widgetData must contain at most 128 keys and 2 MiB.";
        return false;
    }
    for (auto it = data.constBegin(); it != data.constEnd(); ++it)
    {
        if (it.key().isEmpty() || it.key().size() > maximumWidgetKeyLength || !it.value().isString())
        {
            errorCode = "INVALID_ARGUMENT";
            errorMessage = "widgetData keys must be 1..256 characters and values must be strings.";
            return false;
        }
        out.insert(it.key(), it.value().toString());
    }
    return true;
}

bool materializeResource(const std::shared_ptr<UBGraphicsScene>& scene,
                         const QUrl& fetched,
                         const QByteArray& bytes,
                         bool sized,
                         double width,
                         double height,
                         bool hasWidgetData,
                         bool asBackground,
                         const std::shared_ptr<PreparedItem>& prepared,
                         QString& errorCode,
                         QString& errorMessage)
{
    const QString root = scene->document()->persistencePath();
    QString relative;
    const QString suffix = QFileInfo(fetched.path()).suffix().toLower();
    const QString mime = QMimeDatabase().mimeTypeForFileNameAndData(fetched.fileName(), bytes).name();
    if (suffix == "wgt" || (fetched.isLocalFile() && QFileInfo(fetched.toLocalFile()).isDir()))
    {
        const bool expanded = !bytes.isEmpty();
        const QUrl widgetUrl = expanded ? UBBoardController::expandWidgetToTempDir(bytes) : fetched;
        const QString folder = widgetUrl.toLocalFile();
        if (folder.isEmpty() || !QFileInfo::exists(folder + "/config.xml"))
        {
            errorCode = "INVALID_ARGUMENT";
            errorMessage = "The widget package has no valid configuration.";
            return false;
        }
        const QUuid assetId = UBMediaAssetItem::createMediaAssetUuid(folder);
        QString copied = root + "/widgets/" + assetId.toString() + "." + QFileInfo(folder).suffix();
        const bool existed = QFileInfo::exists(copied);
        if (!existed)
        {
            prepared->files.append(copied);
        }
        const bool copiedOK = UBPersistenceManager::persistenceManager()->addGraphicsWidgetToDocument(
            scene->document(), folder, assetId, copied);
        if (expanded)
        {
            QDir(folder).removeRecursively();
        }
        if (!copiedOK)
        {
            errorCode = "IO_ERROR";
            errorMessage = "The widget could not be stored in the document.";
            return false;
        }
        auto* widget = new UBGraphicsW3CWidgetItem(QUrl::fromLocalFile(copied));
        prepared->item.reset(widget);
        if (!widget->canBeContent() || !QFileInfo::exists(widget->mainHtml().toLocalFile()))
        {
            errorCode = "UNSUPPORTED";
            errorMessage = "The widget cannot be used as page content on this platform.";
            return false;
        }
        widget->setOwnFolder(QUrl::fromLocalFile(copied));
        widget->setSnapshotPath(QUrl::fromLocalFile(root + "/widgets/" + widget->uuid().toString() + ".png"));
        if (sized)
        {
            widget->resize(width, height);
        }
    }
    else if (mime == "image/svg+xml" || suffix == "svg")
    {
        QSvgRenderer renderer(bytes);
        if (!renderer.isValid())
        {
            errorCode = "INVALID_ARGUMENT";
            errorMessage = "The SVG is invalid.";
            return false;
        }
        auto* svg = new UBGraphicsSvgItem(bytes);
        prepared->item.reset(svg);
        relative = svg->mediaAssets().value(0);
    }
    else if (mime.startsWith("audio/") || mime.startsWith("video/"))
    {
        relative = (mime.startsWith("audio/") ? "audios/" : "videos/")
            + UBMediaAssetItem::createMediaAssetUuid(bytes).toString() + "." + suffix;
        if (!prepared->write(root + '/' + relative, bytes))
        {
            errorCode = "IO_ERROR";
            errorMessage = "The media could not be stored.";
            return false;
        }
        prepared->item.reset(UBGraphicsMediaItem::createMediaItem(QUrl::fromLocalFile(root + '/' + relative)));
    }
    else
    {
        QBuffer buffer;
        buffer.setData(bytes);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        reader.setAutoTransform(true);
        const QByteArray format = reader.format();
        const QImage image = reader.read();
        if (image.isNull())
        {
            errorCode = "UNSUPPORTED";
            errorMessage = "Use an image, SVG, audio, video or W3C widget.";
            return false;
        }
        auto* pixmap = new UBGraphicsPixmapItem;
        prepared->item.reset(pixmap);
        pixmap->setPixmap(QPixmap::fromImage(image));
        relative = "images/" + UBMediaAssetItem::createMediaAssetUuid(bytes).toString() + ".png." + QString::fromLatin1(format);
        pixmap->setMediaAsset(root, relative);
    }
    if (!prepared->item)
    {
        errorCode = "UNSUPPORTED";
        errorMessage = "The resource format is unavailable.";
        return false;
    }
    if (hasWidgetData && !dynamic_cast<UBGraphicsWidgetItem*>(prepared->item.get()))
    {
        errorCode = "UNSUPPORTED";
        errorMessage = "widgetData is only supported when adding a widget.";
        return false;
    }
    if (asBackground && !prepared->item->data(UBGraphicsItemData::ItemCanBeSetAsBackground).toBool())
    {
        errorCode = "UNSUPPORTED";
        errorMessage = "This resource cannot be set as the page background.";
        return false;
    }
    if (!relative.isEmpty() && !prepared->write(root + '/' + relative, bytes))
    {
        errorCode = "IO_ERROR";
        errorMessage = "The resource could not be stored in the document.";
        return false;
    }
    return true;
}
}

UBFeaturesController* UBOpenBoardAPI::library() const
{
    auto* palette = UBApplication::boardController->paletteManager();
    return palette && palette->featuresWidget() ? palette->featuresWidget()->getFeaturesController() : nullptr;
}

QUrl UBOpenBoardAPI::resourceUrl(const QString& id) const
{
    if (auto* controller = library())
        for (const UBFeature& feature : *controller->getFeatures())
            if (!feature.isFolder() && !feature.inTrash() && resourceId(feature.getFullPath()) == id)
                return feature.getFullPath();
    return {};
}

void UBOpenBoardAPI::fetchResource(const QString& id, const QUrl& url,
                                   const std::function<void(const QUrl&, const QByteArray&)>& complete,
                                   QObject* context,
                                   const std::function<void(const QString&, const QString&)>& onError)
{
    const auto reportError = [this, id, onError](const QString& code, const QString& message)
    {
        if (onError)
        {
            onError(code, message);
        }
        else
        {
            fail(id, code, message);
        }
    };
    if (url.scheme() == QLatin1String("data"))
    {
        const QString raw = url.toString(QUrl::FullyEncoded);
        const int comma = raw.indexOf(QLatin1Char(','));
        if (comma < 5)
        {
            reportError("INVALID_ARGUMENT", "Malformed data URL.");
            return;
        }
        const QString header = raw.mid(5, comma - 5);
        const QStringList headerParts = header.split(QLatin1Char(';'), UB::SplitBehavior::SkipEmptyParts);
        const QString mimeType = headerParts.isEmpty() ? QString() : headerParts.constFirst().trimmed().toLower();
        if (!mimeType.startsWith(QLatin1String("image/")))
        {
            reportError("UNSUPPORTED", "Only image data URLs are supported.");
            return;
        }
        const bool isBase64 = headerParts.size() > 1
                              && headerParts.constLast().trimmed().compare(QLatin1String("base64"), Qt::CaseInsensitive) == 0;
        const QByteArray payload = raw.mid(comma + 1).toLatin1();
        if (payload.isEmpty() || payload.size() > maximumAddObjectParametersBytes)
        {
            reportError("INVALID_ARGUMENT", "Data URL payload is empty or exceeds the size limit.");
            return;
        }
        const QByteArray decoded = isBase64 ? QByteArray::fromBase64(payload) : QByteArray::fromPercentEncoding(payload);
        if (decoded.isEmpty() || decoded.size() > maximumBytes)
        {
            reportError("INVALID_ARGUMENT", "Data URL payload could not be decoded.");
            return;
        }
        complete(url, decoded);
        return;
    }
    if (url.isLocalFile())
    {
        // Reject UNC network share paths (file://server/share) as local files.
        if (!url.host().isEmpty())
        {
            reportError("INVALID_ARGUMENT", "Network share file URLs are not supported.");
            return;
        }
        const QString localPath = url.toLocalFile();
        if (localPath.isEmpty() || localPath.contains(QChar::Null))
        {
            reportError("INVALID_ARGUMENT", "The local file path is invalid.");
            return;
        }
        const QFileInfo info(localPath);
        if (info.isDir())
        {
            complete(url, {});
            return;
        }
        if (!info.exists() || !info.isFile())
        {
            reportError("IO_ERROR", "The source file does not exist or is not a regular file.");
            return;
        }
#ifdef Q_OS_UNIX
        struct stat st {};
        if (::stat(QFile::encodeName(localPath).constData(), &st) != 0 || !S_ISREG(st.st_mode))
        {
            reportError("IO_ERROR", "Only regular local files can be read.");
            return;
        }
#endif
        QFile file(localPath);
        if (!file.open(QIODevice::ReadOnly) || file.isSequential())
        {
            reportError("IO_ERROR", "The source file cannot be opened as a regular file.");
            return;
        }
        QByteArray bytes;
        while (!file.atEnd())
        {
            const qint64 remaining = maximumBytes + 1 - bytes.size();
            const QByteArray chunk = file.read(qMin<qint64>(65536, remaining));
            if (file.error() != QFile::NoError)
            {
                reportError("IO_ERROR", file.errorString());
                return;
            }
            if (chunk.isEmpty())
            {
                break;
            }
            bytes.append(chunk);
            if (bytes.size() > maximumBytes)
            {
                reportError("IO_ERROR", "The source file exceeds 64 MiB.");
                return;
            }
        }
        complete(url, bytes);
        return;
    }
    if ((url.scheme() != "http" && url.scheme() != "https") || url.host().isEmpty() || !url.isValid())
    {
        reportError("INVALID_ARGUMENT", "Use an absolute file, HTTP or HTTPS URL.");
        return;
    }
    auto* manager = new QNetworkAccessManager(this);
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    auto* reply = manager->get(request);
    auto bytes = std::make_shared<QByteArray>();
    reply->setReadBufferSize(1024 * 1024);
    connect(this, &UBAPIRequestDispatcher::closed, reply, &QNetworkReply::abort);
    if (context)
    {
        connect(context, &QObject::destroyed, reply, &QNetworkReply::abort);
    }
    QTimer::singleShot(60000, reply, &QNetworkReply::abort);
    connect(reply, &QIODevice::readyRead, this, [reply, bytes] {
        bytes->append(reply->read(maximumBytes + 1 - bytes->size()));
        if (bytes->size() > maximumBytes)
        {
            reply->abort();
        }
    });
    const QPointer<QObject> contextGuard(context);
    const bool hasContext = context != nullptr;
    connect(reply, &QNetworkReply::finished, this, [this, manager, reply, bytes, complete, reportError, contextGuard, hasContext] {
        manager->deleteLater();
        if (isClosed() || (hasContext && !contextGuard))
        {
            return;
        }
        if (reply->error() != QNetworkReply::NoError || bytes->size() > maximumBytes)
        {
            reportError("IO_ERROR", "The resource download failed, timed out or exceeded 64 MiB.");
            return;
        }
        complete(reply->url(), *bytes);
    });
}

void UBOpenBoardAPI::registerResourceCommands()
{
    using namespace UBAPIValue;
    registerCommand("getResources", objectSchema({{"categoryId", string()}, {"search", string()},
        {"offset", QJsonObject{{"type", "integer"}, {"minimum", 0}}},
        {"limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 100}}}}),
        [this](const QString& id, const QJsonObject& args) {
        auto* controller = library();
        if (!mScope || !mScope->isValid() || !controller) {
            fail(id, "UNAVAILABLE", "The library is unavailable."); return;
        }
        if (!controller->isReady()) { fail(id, "BUSY", "The library is still loading."); return; }
        const QString category = args.value("categoryId").toString(controller->getRootPath());
        QMap<QString, QJsonObject> resources, categories;
        bool found = category == controller->getRootPath();
        for (const UBFeature& feature : *controller->getFeatures()) {
            if (feature.inTrash()) continue;
            const QString path = feature.getFullVirtualPath();
            if (feature.isFolder()) {
                found |= path == category;
                categories.insert(path, {{"categoryId", path}, {"name", feature.getDisplayName()}});
            } else if (path.startsWith(category + '/') &&
                       feature.getDisplayName().contains(args.value("search").toString(), Qt::CaseInsensitive)) {
                const QUrl url = feature.getFullPath();
                const QString key = resourceId(url);
                const bool nativeTool = url.scheme() == QLatin1String("openboardtool");
                QString type = "file";
                switch (feature.getType()) {
                    case FEATURE_IMAGE: type = "image"; break;
                    case FEATURE_AUDIO: type = "audio"; break;
                    case FEATURE_VIDEO: type = "video"; break;
                    case FEATURE_INTERACTIVE: type = "widget"; break;
                    case FEATURE_INTERNAL: type = "tool"; break;
                    case FEATURE_DOCUMENT: type = "document"; break;
                    default: break;
                }
                resources.insert(key, {{"resourceId", key}, {"name", feature.getDisplayName()},
                    {"categoryId", feature.getVirtualPath()}, {"url", url.toString()},
                    {"type", type}, {"favorite", controller->isInFavoriteList(url)},
                    {"origin", nativeTool ? "nativeTool" : "library"},
                    {"availability", nativeTool || QFileInfo(url.toLocalFile()).exists() ? "available" : "missing"}});
            }
        }
        if (!found) { fail(id, "NOT_FOUND", "The library category does not exist."); return; }
        QJsonArray list, categoryList;
        const int offset = args.value("offset").toInt(), limit = args.value("limit").toInt(50);
        int index = 0;
        for (const auto& entry : resources) if (index++ >= offset && list.size() < limit) list.append(entry);
        for (const auto& entry : categories) categoryList.append(entry);
        finish(id, QJsonObject{{"resources", list}, {"categories", categoryList}, {"offset", offset},
            {"total", resources.size()}, {"sequence", static_cast<double>(mSequence)}});
    }, UBAPIProfiles::Board);

    registerCommand("addObject", objectSchema({{"documentId", string()}, {"pageId", string()},
        {"source", objectSchema({{"resourceId", string()}, {"url", string()}})}, {"geometry", naturalFrameSchema()},
        {"background", boolean()},
        {"widgetData", QJsonObject{{"type", "object"}, {"additionalProperties", true}}}},
        {"documentId", "pageId", "source", "geometry"}),
        [this](const QString& id, const QJsonObject& args) { addResource(id, args); },
        UBAPIProfiles::Board, maximumAddObjectParametersBytes);

    const QJsonObject batchItemSchema{
        {"type", "object"},
        {"properties", QJsonObject{
            {"type", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"shape", "text", "object", "stroke"}}}}
        }},
        {"required", QJsonArray{"type"}},
        {"additionalProperties", true}
    };
    registerCommand("addObjects", objectSchema({
        {"documentId", string()},
        {"pageId", string()},
        {"objects", QJsonObject{{"type", "array"}, {"items", batchItemSchema},
                                {"minItems", 1}, {"maxItems", maximumBatchObjects}}}
    }, {"documentId", "pageId", "objects"}),
        [this](const QString& id, const QJsonObject& args) { addObjectBatch(id, args); },
        UBAPIProfiles::Board, maximumAddObjectParametersBytes);
}

void UBOpenBoardAPI::addResource(const QString& id, const QJsonObject& args, bool camera)
{
    const auto source = args.value("source").toObject(), geometry = args.value("geometry").toObject();
    const bool sized = geometry.contains("width") || geometry.contains("height");
    const double width = geometry.value("width").toDouble(), height = geometry.value("height").toDouble();
    if (source.size() != 1 || !geometry.contains("x") || !geometry.contains("y")) {
        fail(id, "INVALID_ARGUMENT", "Supply exactly one source and a position."); return;
    }
    if (sized && (!geometry.contains("width") || !geometry.contains("height"))) {
        fail(id, "INVALID_ARGUMENT", "Supply both width and height, or omit both to use the natural size."); return;
    }
    if (sized && (width <= 0 || height <= 0 || width > 1000000 || height > 1000000)) {
        fail(id, "INVALID_ARGUMENT", "Supply positive, bounded dimensions."); return;
    }
    bool hasWidgetData = false;
    QMap<QString, QString> initialWidgetData;
    QString parseErrorCode;
    QString parseErrorMessage;
    if (!parseWidgetData(args, hasWidgetData, initialWidgetData, parseErrorCode, parseErrorMessage))
    {
        fail(id, parseErrorCode, parseErrorMessage);
        return;
    }
    const bool asBackground = args.value("background").toBool(false);
    const QString sourceId = source.value("resourceId").toString();
    const QUrl url = source.contains("resourceId") ? resourceUrl(sourceId) : QUrl(source.value("url").toString());
    if (url.isEmpty()) { fail(id, "NOT_FOUND", "The resource does not exist."); return; }
    if (url.scheme() == QLatin1String("openboardtool"))
    {
        if (hasWidgetData)
        {
            fail(id, "UNSUPPORTED", "widgetData is only supported when adding a widget.");
            return;
        }
        if (asBackground)
        {
            fail(id, "UNSUPPORTED", "Native tools cannot be set as the page background.");
            return;
        }
        insertNativeTool(id, args, url, geometry, sized);
        return;
    }
    auto scene = requireScene(id, args.value("documentId").toString(), args.value("pageId").toString(), true);
    if (!scene) return;
    const auto valid = mScope->pageGuard(QUuid(args.value("documentId").toString()), scene->uuid());
    fetchResource(id, url, [this, id, args, scene, valid, url, sourceId, geometry, sized, width, height, camera, asBackground, hasWidgetData, initialWidgetData](const QUrl& fetched, const QByteArray& bytes) {
        if (!valid() || UBApplication::boardController->activeScene() != scene) {
            fail(id, "CONTEXT_CHANGED", "The target page changed during resource loading."); return;
        }
        auto prepared = std::make_shared<PreparedItem>();
        QString errorCode;
        QString errorMessage;
        if (!materializeResource(scene, fetched, bytes, sized, width, height, hasWidgetData, asBackground,
                                 prepared, errorCode, errorMessage))
        {
            fail(id, errorCode, errorMessage);
            return;
        }
        // One throwaway context object per insertion: the timeout, the content-loaded
        // signals and the connection teardown all funnel into the single-shot callback.
        auto* operation = new QObject(this);
        auto done = std::make_shared<bool>(false);
        const auto insert = [this, id, args, scene, prepared, operation, done, geometry, sized, width, height, url, sourceId, camera](bool loaded) {
            if (*done) return;
            *done = true;
            operation->deleteLater();
            if (isClosed()) return;
            if (!loaded) { fail(id, camera ? "UNAVAILABLE" : "IO_ERROR", camera ? "No camera stream is available. Check the device and its permission." : "The resource could not be loaded."); return; }
            const auto currentScene = requireScene(id, args.value("documentId").toString(), args.value("pageId").toString(), true);
            if (!currentScene) return;
            if (currentScene != scene) {
                fail(id, "CONTEXT_CHANGED", "The target page was reloaded during resource loading."); return;
            }
            auto* item = prepared->item.get();
            const QRectF frame = item->boundingRect();
            if (frame.isEmpty()) { fail(id, "INVALID_ARGUMENT", "The resource has an empty frame."); return; }
            if (sized)
                item->setTransform(QTransform::fromScale(width / frame.width(), height / frame.height()));
            item->setPos(geometry.value("x").toDouble(), geometry.value("y").toDouble());
            item->setFlag(QGraphicsItem::ItemIsMovable);
            item->setFlag(QGraphicsItem::ItemIsSelectable);
            auto* native = dynamic_cast<UBItem*>(item);
            const bool isDataUrl = url.scheme() == QLatin1String("data");
            const QUrl storedSource = isDataUrl ? QUrl() : url;
            const QString storedResourceId = sourceId.isEmpty() ? (isDataUrl ? QString() : resourceId(url)) : sourceId;
            native->setSource(storedSource, storedResourceId);
            const QString objectId = native->uuid().toString(QUuid::WithoutBraces);
            const bool asBackground = args.value("background").toBool(false);
            QPointer<UBOpenBoardAPI> guard(this);
            QJsonObject object;
            {
                UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
                if (asBackground)
                {
                    scene->addBackgroundContentItem(prepared->item.release(),
                                                    dynamic_cast<UBGraphicsPixmapItem*>(item) != nullptr);
                }
                else
                {
                    scene->addContentItem(prepared->item.release());
                }
                prepared->committed = true;
                if (auto* media = dynamic_cast<UBGraphicsMediaItem*>(item))
                    connect(UBApplication::boardController, &UBBoardController::activeSceneChanged, media, &UBGraphicsMediaItem::activeSceneChanged);
                object = UBAPIObjectObserver::capture(*scene, canUnlock()).objects.value(objectId);
                if (camera) mCameras.insert(native->uuid(), dynamic_cast<UBGraphicsWidgetItem*>(item));
            }
            if (guard && !isClosed()) {
                QJsonObject effective;
                if (object.contains("width") && object.contains("height")) {
                    effective = {{"x", object.value("x")}, {"y", object.value("y")},
                                 {"width", object.value("width")}, {"height", object.value("height")}};
                } else {
                    const QRectF bounds = item->mapRectToScene(item->boundingRect());
                    effective = {{"x", bounds.x()}, {"y", bounds.y()},
                                 {"width", bounds.width()}, {"height", bounds.height()}};
                }
                finish(id, QJsonObject{{"object", object}, {"sequence", static_cast<double>(mSequence)},
                                       {"geometry", effective},
                                       {"resource", QJsonObject{{"url", storedSource.toString()},
                                                                {"resourceId", storedResourceId}}}});
            }
        };
        connect(this, &UBAPIRequestDispatcher::closed, operation, &QObject::deleteLater);
        QTimer::singleShot(30000, operation, [insert] { insert(false); });
        if (auto* widget = dynamic_cast<UBGraphicsWidgetItem*>(prepared->item.get())) {
            for (auto it = initialWidgetData.constBegin(); it != initialWidgetData.constEnd(); ++it)
            {
                widget->setPreference(it.key(), it.value());
            }
            connect(widget, &UBGraphicsWidgetItem::contentLoaded, operation, [widget, operation, insert, camera](bool loaded) {
                if (!loaded || !camera) { insert(loaded); return; }
                auto* poll = new QTimer(operation);
                poll->setInterval(100);
                const QPointer<UBGraphicsWidgetItem> widgetGuard(widget);
                connect(poll, &QTimer::timeout, operation, [widgetGuard, guard = QPointer<QObject>(operation), insert] {
                    if (!widgetGuard) { insert(false); return; }
                    widgetGuard->evaluateScript("(() => { const v = document.querySelector('video'); return { live: !!(v && v.srcObject && v.srcObject.getVideoTracks().some(t => t.readyState === 'live')), error: document.documentElement.dataset.cameraError || '' }; })()",
                        [guard, insert](const QVariant& value) {
                        if (!guard) return;
                        const auto state = value.toMap();
                        if (state.value("live").toBool()) insert(true);
                        else if (!state.value("error").toString().isEmpty()) insert(false);
                    });
                });
                poll->start();
            });
            widget->initAPI();
            widget->loadMainHtml();
        } else if (auto* media = dynamic_cast<UBGraphicsMediaItem*>(prepared->item.get())) {
            connect(media->player(), &QMediaPlayer::mediaStatusChanged, operation, [insert](QMediaPlayer::MediaStatus status) {
                if (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia) insert(true);
                else if (status == QMediaPlayer::InvalidMedia) insert(false);
            });
            if (media->player()->mediaStatus() == QMediaPlayer::LoadedMedia) insert(true);
        } else insert(true);
    });
}

void UBOpenBoardAPI::insertNativeTool(const QString& id, const QJsonObject& args, const QUrl& url,
                                      const QJsonObject& geometry, bool sized)
{
    auto scene = requireScene(id, args.value("documentId").toString(), args.value("pageId").toString(), true);
    if (!scene)
        return;
    if (UBApplication::boardController->activeScene() != scene) {
        fail(id, "CONTEXT_CHANGED", "The target page is not the active board scene."); return;
    }
    const auto valid = mScope->pageGuard(QUuid(args.value("documentId").toString()), scene->uuid());
    if (!valid()) { fail(id, "CONTEXT_CHANGED", "The target page changed."); return; }
    const auto before = UBAPIObjectObserver::capture(*scene);
    if (!before.error.isEmpty()) { fail(id, "INTERNAL_ERROR", before.error); return; }
    const double width = geometry.value("width").toDouble(), height = geometry.value("height").toDouble();
    const QPointF position = sized ? QPointF(geometry.value("x").toDouble() + width / 2.0,
                                             geometry.value("y").toDouble() + height / 2.0)
                                   : QPointF(geometry.value("x").toDouble(), geometry.value("y").toDouble());
    QPointer<UBOpenBoardAPI> guard(this);
    {
        UBNativeChangeScope origin(UBNativeChange::api(id));
        UBApplication::boardController->downloadURL(url, QString(), position,
                                                    sized ? QSize(qRound(width), qRound(height)) : QSize());
    }
    if (!guard || isClosed())
        return;
    const auto after = UBAPIObjectObserver::capture(*scene, canUnlock());
    if (!after.error.isEmpty()) { fail(id, "INTERNAL_ERROR", after.error); return; }
    QString createdId;
    for (auto it = after.objects.constBegin(); it != after.objects.constEnd() && createdId.isEmpty(); ++it)
        if (!before.objects.contains(it.key()))
            createdId = it.key();
    if (createdId.isEmpty()) {
        fail(id, "UNSUPPORTED", "The native tool is unavailable or produced no page content."); return;
    }
    const QJsonObject object = after.objects.value(createdId);
    const QJsonObject effective = object.value("bounds").toObject();
    finish(id, QJsonObject{{"object", object}, {"sequence", static_cast<double>(mSequence)},
                           {"geometry", effective},
                           {"resource", QJsonObject{{"url", url.toString()}, {"resourceId", resourceId(url)}}}});
}

void UBOpenBoardAPI::addObjectBatch(const QString& id, const QJsonObject& args)
{
    using namespace UBAPIValue;
    const QString documentId = args.value("documentId").toString();
    const QString pageId = args.value("pageId").toString();
    const auto scene = requireScene(id, documentId, pageId, true);
    if (!scene)
    {
        return;
    }

    const QJsonObject shapeGeometrySchema = objectSchema({
        {"x", number()}, {"y", number()}, {"width", number()}, {"height", number()},
        {"x1", number()}, {"y1", number()}, {"x2", number()}, {"y2", number()}
    });
    const QJsonObject shapeStyleSchema = objectSchema({
        {"outline", colorSchema()}, {"fill", colorSchema()}, {"thickness", number()}
    });
    const QJsonObject shapeEntrySchema = objectSchema({
        {"type", string()},
        {"shape", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"rect", "ellipse", "line", "arrow"}}}},
        {"geometry", shapeGeometrySchema},
        {"style", shapeStyleSchema},
        {"background", boolean()}
    }, {"type", "shape", "geometry"});
    const QJsonObject textEntrySchema = objectSchema({
        {"type", string()},
        {"text", string()},
        {"runs", textRunsSchema()},
        {"geometry", frameSchema()},
        {"style", textStyleSchema()}
    }, {"type", "geometry"});
    const QJsonObject resourceEntrySchema = objectSchema({
        {"type", string()},
        {"source", objectSchema({{"resourceId", string()}, {"url", string()}})},
        {"geometry", naturalFrameSchema()},
        {"background", boolean()},
        {"widgetData", QJsonObject{{"type", "object"}, {"additionalProperties", true}}}
    }, {"type", "source", "geometry"});
    const QJsonObject strokeEntrySchema = objectSchema({
        {"type", string()},
        {"points", QJsonObject{{"type", "array"}, {"items", pointSchema()}, {"minItems", 2}, {"maxItems", 4096}}},
        {"tool", enumeration({"pen", "marker"})},
        {"color", colorSchema()},
        {"width", number()}
    }, {"type", "points"});

    struct BatchSlot
    {
        bool isResource = false;
        bool asBackground = false;
        bool sized = false;
        double width = 0;
        double height = 0;
        bool hasWidgetData = false;
        QMap<QString, QString> widgetData;
        QString sourceId;
        QString objectId;
        QUrl url;
        QJsonObject geometry;
        std::shared_ptr<PreparedItem> prepared;
        bool ready = false;
    };

    const QJsonArray requested = args.value("objects").toArray();
    QVector<BatchSlot> entries;
    entries.reserve(requested.size());
    int backgroundCount = 0;
    int asyncCount = 0;

    for (const auto& entryValue : requested)
    {
        const QJsonObject entry = entryValue.toObject();
        const QString kind = entry.value("type").toString();
        BatchSlot slot;
        slot.prepared = std::make_shared<PreparedItem>();
        QString errorCode;
        QString errorMessage;

        if (kind == "shape")
        {
            if (!validate(entry, shapeEntrySchema))
            {
                fail(id, "INVALID_ARGUMENT", "Invalid shape entry in addObjects.");
                return;
            }
            slot.asBackground = entry.value("background").toBool(false);
            if (slot.asBackground)
            {
                ++backgroundCount;
            }
            slot.prepared->item = buildShapeItem(entry, errorCode, errorMessage);
            if (!slot.prepared->item)
            {
                fail(id, errorCode, errorMessage);
                return;
            }
            slot.ready = true;
        }
        else if (kind == "text")
        {
            if (!validate(entry, textEntrySchema))
            {
                fail(id, "INVALID_ARGUMENT", "Invalid text entry in addObjects.");
                return;
            }
            slot.prepared->item = buildTextItem(entry, errorCode, errorMessage);
            if (!slot.prepared->item)
            {
                fail(id, errorCode, errorMessage);
                return;
            }
            slot.ready = true;
        }
        else if (kind == "stroke")
        {
            if (!validate(entry, strokeEntrySchema))
            {
                fail(id, "INVALID_ARGUMENT", "Invalid stroke entry in addObjects.");
                return;
            }
            slot.prepared->item = buildStrokeItem(scene, entry, slot.objectId, errorCode, errorMessage);
            if (!slot.prepared->item)
            {
                fail(id, errorCode, errorMessage);
                return;
            }
            slot.ready = true;
        }
        else if (kind == "object")
        {
            if (!validate(entry, resourceEntrySchema))
            {
                fail(id, "INVALID_ARGUMENT", "Invalid object entry in addObjects.");
                return;
            }
            const QJsonObject source = entry.value("source").toObject();
            const QJsonObject geometry = entry.value("geometry").toObject();
            const bool sized = geometry.contains("width") || geometry.contains("height");
            const double width = geometry.value("width").toDouble();
            const double height = geometry.value("height").toDouble();
            if (source.size() != 1 || !geometry.contains("x") || !geometry.contains("y"))
            {
                fail(id, "INVALID_ARGUMENT", "Supply exactly one source and a position.");
                return;
            }
            if (sized && (!geometry.contains("width") || !geometry.contains("height")))
            {
                fail(id, "INVALID_ARGUMENT", "Supply both width and height, or omit both to use the natural size.");
                return;
            }
            if (sized && (width <= 0 || height <= 0 || width > 1000000 || height > 1000000))
            {
                fail(id, "INVALID_ARGUMENT", "Supply positive, bounded dimensions.");
                return;
            }
            if (!parseWidgetData(entry, slot.hasWidgetData, slot.widgetData, errorCode, errorMessage))
            {
                fail(id, errorCode, errorMessage);
                return;
            }
            slot.sourceId = source.value("resourceId").toString();
            slot.url = source.contains("resourceId") ? resourceUrl(slot.sourceId) : QUrl(source.value("url").toString());
            if (slot.url.isEmpty())
            {
                fail(id, "NOT_FOUND", "The resource does not exist.");
                return;
            }
            if (slot.url.scheme() == QLatin1String("openboardtool"))
            {
                fail(id, "UNSUPPORTED", "Native tools cannot be added in a batch.");
                return;
            }
            slot.isResource = true;
            slot.asBackground = entry.value("background").toBool(false);
            if (slot.asBackground)
            {
                ++backgroundCount;
            }
            slot.sized = sized;
            slot.width = width;
            slot.height = height;
            slot.geometry = geometry;
            ++asyncCount;
        }
        else
        {
            fail(id, "INVALID_ARGUMENT", "Unsupported object entry type in addObjects.");
            return;
        }

        if (backgroundCount > 1)
        {
            fail(id, "INVALID_ARGUMENT", "At most one object in addObjects can be set as the page background.");
            return;
        }
        entries.append(std::move(slot));
    }

    struct BatchState
    {
        QVector<BatchSlot> entries;
        int remaining = 0;
        bool settled = false;
        bool launching = true;
    };
    auto state = std::make_shared<BatchState>();
    state->entries = std::move(entries);
    state->remaining = asyncCount;

    auto* operation = new QObject(this);
    connect(this, &UBAPIRequestDispatcher::closed, operation, &QObject::deleteLater);
    const auto valid = mScope->pageGuard(QUuid(documentId), scene->uuid());

    const auto failBatch = [this, id, state, operation](const QString& code, const QString& message)
    {
        if (state->settled)
        {
            return;
        }
        state->settled = true;
        operation->deleteLater();
        state->entries.clear();
        if (!isClosed())
        {
            fail(id, code, message);
        }
    };

    const auto tryCommit = [this, id, documentId, pageId, scene, state, operation]()
    {
        if (state->settled || state->launching || state->remaining > 0)
        {
            return;
        }
        state->settled = true;
        operation->deleteLater();
        if (isClosed())
        {
            state->entries.clear();
            return;
        }
        const auto currentScene = requireScene(id, documentId, pageId, true);
        if (!currentScene)
        {
            state->entries.clear();
            return;
        }
        if (currentScene != scene)
        {
            state->entries.clear();
            fail(id, "CONTEXT_CHANGED", "The target page was reloaded during batch loading.");
            return;
        }
        for (const auto& slot : state->entries)
        {
            if (slot.isResource && (!slot.prepared || !slot.prepared->item || slot.prepared->item->boundingRect().isEmpty()))
            {
                state->entries.clear();
                fail(id, "INVALID_ARGUMENT", "The resource has an empty frame.");
                return;
            }
        }

        QPointer<UBOpenBoardAPI> guard(this);
        QJsonArray createdObjects;
        {
            UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
            const bool useUndo = scene->isURStackIsEnabled();
            if (useUndo)
            {
                UBApplication::undoStack->beginMacro(UBSettings::undoCommandTransactionName);
            }
            QStringList createdIds;
            createdIds.reserve(state->entries.size());
            for (auto& slot : state->entries)
            {
                auto* item = slot.prepared->item.get();
                if (slot.isResource)
                {
                    const QRectF frame = item->boundingRect();
                    if (slot.sized)
                    {
                        item->setTransform(QTransform::fromScale(slot.width / frame.width(), slot.height / frame.height()));
                    }
                    item->setPos(slot.geometry.value("x").toDouble(), slot.geometry.value("y").toDouble());
                    item->setFlag(QGraphicsItem::ItemIsMovable);
                    item->setFlag(QGraphicsItem::ItemIsSelectable);
                    auto* native = dynamic_cast<UBItem*>(item);
                    const bool isDataUrl = slot.url.scheme() == QLatin1String("data");
                    const QUrl storedSource = isDataUrl ? QUrl() : slot.url;
                    const QString storedResourceId = slot.sourceId.isEmpty()
                        ? (isDataUrl ? QString() : resourceId(slot.url))
                        : slot.sourceId;
                    native->setSource(storedSource, storedResourceId);
                }
                createdIds.append(slot.objectId.isEmpty()
                                  ? dynamic_cast<UBItem*>(item)->uuid().toString(QUuid::WithoutBraces)
                                  : slot.objectId);
                if (slot.asBackground)
                {
                    scene->addBackgroundContentItem(slot.prepared->item.release(),
                                                    slot.isResource && dynamic_cast<UBGraphicsPixmapItem*>(item) != nullptr);
                }
                else
                {
                    scene->addContentItem(slot.prepared->item.release());
                }
                slot.prepared->committed = true;
                if (auto* media = dynamic_cast<UBGraphicsMediaItem*>(item))
                {
                    connect(UBApplication::boardController, &UBBoardController::activeSceneChanged,
                            media, &UBGraphicsMediaItem::activeSceneChanged);
                }
            }
            if (useUndo)
            {
                UBApplication::undoStack->endMacro();
            }
            const auto after = UBAPIObjectObserver::capture(*scene, canUnlock());
            for (const QString& objectId : createdIds)
            {
                createdObjects.append(after.objects.value(objectId));
            }
        }
        if (guard && !isClosed())
        {
            finish(id, QJsonObject{{"objects", createdObjects}, {"sequence", static_cast<double>(mSequence)}});
        }
    };

    const auto markReady = [state, failBatch, tryCommit](int index, bool loaded)
    {
        if (state->settled || index < 0 || index >= state->entries.size() || state->entries[index].ready)
        {
            return;
        }
        if (!loaded)
        {
            failBatch("IO_ERROR", "The resource could not be loaded.");
            return;
        }
        state->entries[index].ready = true;
        --state->remaining;
        if (state->remaining == 0)
        {
            tryCommit();
        }
    };

    if (asyncCount > 0)
    {
        QTimer::singleShot(30000, operation, [failBatch]
        {
            failBatch("IO_ERROR", "The batch resource load timed out.");
        });
    }

    for (int index = 0; index < state->entries.size(); ++index)
    {
        if (state->settled)
        {
            break;
        }
        if (!state->entries[index].isResource)
        {
            continue;
        }
        const QUrl url = state->entries[index].url;
        fetchResource(id, url,
            [scene, valid, state, operation, index, failBatch, markReady](const QUrl& fetched, const QByteArray& bytes)
        {
            if (state->settled)
            {
                return;
            }
            if (!valid() || UBApplication::boardController->activeScene() != scene)
            {
                failBatch("CONTEXT_CHANGED", "The target page changed during resource loading.");
                return;
            }
            auto& slot = state->entries[index];
            QString errorCode;
            QString errorMessage;
            if (!materializeResource(scene, fetched, bytes, slot.sized, slot.width, slot.height,
                                     slot.hasWidgetData, slot.asBackground, slot.prepared,
                                     errorCode, errorMessage))
            {
                failBatch(errorCode, errorMessage);
                return;
            }
            if (auto* widget = dynamic_cast<UBGraphicsWidgetItem*>(slot.prepared->item.get()))
            {
                for (auto it = slot.widgetData.constBegin(); it != slot.widgetData.constEnd(); ++it)
                {
                    widget->setPreference(it.key(), it.value());
                }
                connect(widget, &UBGraphicsWidgetItem::contentLoaded, operation, [index, markReady](bool loaded)
                {
                    markReady(index, loaded);
                });
                widget->initAPI();
                widget->loadMainHtml();
            }
            else if (auto* media = dynamic_cast<UBGraphicsMediaItem*>(slot.prepared->item.get()))
            {
                connect(media->player(), &QMediaPlayer::mediaStatusChanged, operation,
                        [index, markReady](QMediaPlayer::MediaStatus status)
                {
                    if (status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia)
                    {
                        markReady(index, true);
                    }
                    else if (status == QMediaPlayer::InvalidMedia)
                    {
                        markReady(index, false);
                    }
                });
                if (media->player()->mediaStatus() == QMediaPlayer::LoadedMedia)
                {
                    markReady(index, true);
                }
            }
            else
            {
                markReady(index, true);
            }
        }, operation, failBatch);
    }

    state->launching = false;
    if (!state->settled && state->remaining == 0)
    {
        tryCommit();
    }
}
