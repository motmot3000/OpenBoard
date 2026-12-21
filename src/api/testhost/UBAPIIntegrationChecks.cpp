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

#include "api/testhost/UBAPITestHost.h"
#include "api/core/UBAPIWidgetHost.h"
#include "api/core/UBAPIWorkScope.h"
#include "adaptors/UBExportAdaptor.h"
#include "api/openboard/UBOpenBoardAPI.h"
#include "board/UBBoardController.h"
#include "board/UBBoardPaletteManager.h"
#include "board/UBDrawingController.h"
#include "board/UBFeaturesController.h"
#include "core/UBApplication.h"
#include "core/UBApplicationProfile.h"
#include "core/UBDocumentManager.h"
#include "core/UBSettings.h"
#include "document/UBDocument.h"
#include "document/UBDocumentController.h"
#include "document/UBDocumentToc.h"
#include "domain/UBGraphicsItemDelegate.h"
#include "domain/UBGraphicsScene.h"
#include "domain/UBGraphicsWidgetItem.h"
#include "domain/UBWebEngineView.h"
#include "frameworks/UBFileSystemUtils.h"
#include "gui/UBActionPalette.h"
#include "gui/UBFeaturesWidget.h"
#include "gui/UBMainWindow.h"
#include "gui/UBToolWidget.h"

#include <QAction>
#include <QBuffer>
#include <QDataStream>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QImage>
#include <QJsonArray>
#include <QPixmap>
#include <QSaveFile>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>

#ifdef Q_OS_WIN
#include <quazip.h>
#include <quazipfile.h>
#else
#include "quazip.h"
#include "quazipfile.h"
#endif

QJsonObject UBAPITestBridge::prepareIntegrationFixtures()
{
    const auto* profile = UBApplicationProfile::current();
    if (!profile) return {};
    auto directory = std::make_shared<QTemporaryDir>(profile->path("temporary/integration-XXXXXX"));
    if (!directory->isValid()) return {};
    if (mApi) mApi->authorizeDestination(directory->path());
    const auto write = [&](const QString& name, const QByteArray& data) {
        QSaveFile file(directory->filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
    };
    QImage image(120, 80, QImage::Format_ARGB32);
    image.fill(QColor("#3478A6"));
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG")) return {};
    QByteArray wave;
    QDataStream audio(&wave, QIODevice::WriteOnly);
    audio.setByteOrder(QDataStream::LittleEndian);
    constexpr int samples = 8000 * 5; // 5 s of a square wave at 8 kHz, 16-bit mono.
    audio.writeRawData("RIFF", 4); audio << quint32(36 + samples * 2);
    audio.writeRawData("WAVEfmt ", 8); audio << quint32(16) << quint16(1) << quint16(1)
        << quint32(8000) << quint32(16000) << quint16(2) << quint16(16);
    audio.writeRawData("data", 4); audio << quint32(samples * 2);
    for (int index = 0; index < samples; ++index) audio << qint16(index % 80 < 40 ? 1000 : -1000);
    if (!write("image.png", png) || !write("sound.wav", wave) || !write("broken.png", "invalid image")
        || !write("page.html", "<!doctype html><title>OpenBoard API fixture</title><p>Loaded locally</p>")) return {};
    const QString seedWidgetPath = UBGraphicsW3CWidgetItem::createHtmlWrapperInDir(
        QStringLiteral("<script>"
                       "const seenOnLoad = window.sankore ? window.sankore.preference('seed', 'missing') : 'no-sankore';"
                       "window.openboardReady.then(async ({openboard}) => {"
                       "  const res = await openboard.getWidgetData({key: 'seed'});"
                       "  if (res.ok && res.data.exists) {"
                       "    await openboard.setWidgetData({key: 'verified', value: seenOnLoad + '|' + res.data.value});"
                       "  }"
                       "});"
                       "</script>"),
        QDir(directory->path()), QSize(240, 160), QStringLiteral("seed"));
    if (seedWidgetPath.isEmpty()) return {};
    auto* server = new QTcpServer(this);
    if (!server->listen(QHostAddress::LocalHost)) { delete server; return {}; }
    // Keep the fixture directory alive until the server is destroyed.
    connect(server, &QObject::destroyed, this, [directory] {});
    connect(server, &QTcpServer::newConnection, server, [server, png] {
        while (auto* socket = server->nextPendingConnection()) {
            auto request = std::make_shared<QByteArray>();
            auto replied = std::make_shared<bool>(false);
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, socket, [socket, png, request, replied] {
                request->append(socket->readAll());
                if (*replied || !request->contains("\r\n\r\n")) return;
                *replied = true;
                QTimer::singleShot(request->contains("/slow.png") ? 500 : 0, socket, [socket, png] {
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: "
                                  + QByteArray::number(png.size()) + "\r\nConnection: close\r\n\r\n" + png);
                    socket->disconnectFromHost();
                });
            });
        }
    });
    const auto url = [&](const QString& name) { return QUrl::fromLocalFile(directory->filePath(name)).toString(); };
    const QString base = "http://127.0.0.1:" + QString::number(server->serverPort());
    return {{"image", url("image.png")}, {"audio", url("sound.wav")}, {"broken", url("broken.png")},
        {"html", url("page.html")}, {"widget", QUrl::fromLocalFile(seedWidgetPath).toString()},
        {"pdf", url("export.pdf")}, {"pdfSubset", url("export-subset.pdf")},
        {"png", url("export-page.png")}, {"openboard", url("export.ubz")},
        {"remote", base + "/image.png"}, {"delayed", base + "/slow.png"}};
}

QJsonObject UBAPITestBridge::widgetPreferences(const QString& objectId) const
{
    const auto scene = UBApplication::boardController ? UBApplication::boardController->activeScene() : nullptr;
    if (!UBApplicationProfile::current() || !scene)
    {
        return {};
    }
    const auto* widget = dynamic_cast<UBGraphicsWidgetItem*>(scene->itemForUuid(QUuid(objectId)));
    if (!widget)
    {
        return {};
    }
    QJsonObject result;
    const QMap<QString, QString> prefs = widget->preferences();
    for (auto it = prefs.constBegin(); it != prefs.constEnd(); ++it)
    {
        result.insert(it.key(), it.value());
    }
    return result;
}

bool UBAPITestBridge::armFileDialogCancellation()
{
    if (!UBApplicationProfile::current()) return false;
    auto* timer = new QTimer(this);
    timer->setInterval(10);
    connect(timer, &QTimer::timeout, this, [timer] {
        for (auto* widget : QApplication::topLevelWidgets()) {
            if (auto* dialog = qobject_cast<QFileDialog*>(widget); dialog && dialog->isVisible()) {
                timer->stop(); timer->deleteLater(); dialog->reject(); return;
            }
        }
    });
    QTimer::singleShot(5000, timer, &QObject::deleteLater);
    timer->start();
    return true;
}

bool UBAPITestBridge::insertNativeResource(const QString& resourceId)
{
    if (!UBApplicationProfile::current()) return false;
    auto* board = UBApplication::boardController;
    auto* library = board->paletteManager()->featuresWidget()->getFeaturesController();
    for (const auto& feature : *library->getFeatures()) {
        if (UBFeaturesController::resourceId(feature.getFullPath()) == resourceId) {
            board->downloadURL(feature.getFullPath(), QString(), QPointF(40, 30), QSize(240, 140));
            return true;
        }
    }
    return false;
}

bool UBAPITestBridge::runNativeOperation(const QString& operation)
{
    auto* board = UBApplication::boardController;
    auto* documents = UBApplication::documentController;
    auto* window = UBApplication::mainWindow;
    if (!UBApplicationProfile::current() || !board || !documents || !window)
    {
        return false;
    }

    if (operation == "capture" || operation == "discard")
    {
        QPixmap capture(40, 30);
        capture.fill(Qt::darkCyan);
        board->paletteManager()->addItem(capture);
        if (operation == "capture")
        {
            window->actionAddItemToCurrentPage->trigger();
        }
        else
        {
            board->paletteManager()->addItemPalette()->close();
        }
        return true;
    }

    // The documents interface acts on its selection: select the board's document.
    documents->selectDocument(board->selectedDocument());
    documents->pageSelectionChanged();
    QAction* action = nullptr;
    if (operation == "import")
    {
        action = window->actionImport;
    }
    else if (operation == "folder")
    {
        action = window->actionNewFolder;
    }
    else if (operation == "export")
    {
        for (auto* adaptor : UBDocumentManager::documentManager()->supportedExportAdaptors())
        {
            if (adaptor->associatedAction() && adaptor->associatedAction()->isEnabled())
            {
                action = adaptor->associatedAction();
                break;
            }
        }
    }
    if (!action || !action->isEnabled() || (operation != "folder" && !armFileDialogCancellation()))
    {
        return false;
    }

    // Native file dialogs run a nested event loop: trigger once this call has returned.
    QTimer::singleShot(0, action, &QAction::trigger);
    return true;
}

QJsonObject UBAPITestBridge::checkSessionCleanup(const QString& resourceId, const QString& sourceUrl)
{
    if (!UBApplicationProfile::current()) return {{"ok", false}};
    auto* board = UBApplication::boardController;
    auto* library = board->paletteManager()->featuresWidget()->getFeaturesController();
    QUrl resource;
    for (const auto& feature : *library->getFeatures())
        if (UBFeaturesController::resourceId(feature.getFullPath()) == resourceId) resource = feature.getFullPath();
    if (resource.isEmpty()) return {{"ok", false}, {"message", "The cleanup resource is missing."}};
    const auto scope = std::make_shared<UBAPIWorkScope>();
    scope->adoptDocument(UBDocument::getDocument(board->selectedDocument()));
    UBOpenBoardAPI api(scope);
    QJsonObject result;
    connect(&api, &UBAPIRequestDispatcher::requestFinished, &api, [&result](const QString&, const QJsonObject& value) { result = value; });
    int number = 0;
    const auto call = [&](const QString& method, const QJsonObject& args) {
        result = {};
        api.execute(api.connectionId() + ":" + QString::number(++number), method, args.toVariantMap());
        return result;
    };
    auto* preferences = UBSettings::settings();
    auto* setting = preferences->appToolBarPositionedAtTop;
    const bool original = setting->get().toBool();
    const bool favorite = library->isInFavoriteList(resource);
    const int originalPenWidth = preferences->penWidthIndex();
    const int originalMarkerWidth = preferences->markerWidthIndex();
    const int originalEraserWidth = preferences->eraserWidthIndex();
    const int durablePenWidthBefore = preferences->value("Board/PenLineWidthIndex", 0).toInt();
    const int durableEraserWidthBefore = preferences->value("Board/EraserCircleWidthIndex", 1).toInt();
    const QColor originalPenLight = preferences->penColor(false);
    const QColor originalPenDark = preferences->penColor(true);
    const qreal originalMarkerAlpha = preferences->markerAlpha();
    const qreal durableMarkerAlphaBefore = preferences->value("Board/MarkerAlpha", 0.5).toDouble();
    bool ok = call("setSettings", {{"changes", QJsonObject{{"toolbarPosition", original ? "bottom" : "top"}}},
        {"persistence", "session"}}).value("ok").toBool();
    setting->set(original); // A durable native change must survive removal of the overlay.
    ok &= setting->get().toBool() != original;
    // Session tool settings (the default) must never overwrite durable user preferences.
    const int sessionPenWidth = (originalPenWidth + 1) % 3;
    const int sessionEraserWidth = (originalEraserWidth + 1) % 3;
    const int sessionMarkerWidth = (originalMarkerWidth + 1) % 3;
    ok &= call("setToolSettings", {
        {"tool", "pen"},
        {"settings", QJsonObject{{"presetIndex", sessionPenWidth},
                                 {"color", QJsonObject{{"onLight", QJsonObject{{"rgb", "#13579B"}, {"opacity", 0.8}}},
                                                       {"onDark", QJsonObject{{"rgb", "#AACCFF"}, {"opacity", 0.9}}}}}}}
    }).value("ok").toBool();
    ok &= call("setToolSettings", {
        {"tool", "eraser"},
        {"settings", QJsonObject{{"presetIndex", sessionEraserWidth}}}
    }).value("ok").toBool();
    ok &= call("setToolSettings", {
        {"tool", "marker"},
        {"settings", QJsonObject{{"presetIndex", sessionMarkerWidth}, {"opacity", 0.25}}}
    }).value("ok").toBool();
    ok &= preferences->penWidthIndex() == sessionPenWidth
        && preferences->eraserWidthIndex() == sessionEraserWidth
        && preferences->markerWidthIndex() == sessionMarkerWidth
        && preferences->penColor(false).rgb() == QColor("#13579B").rgb()
        && preferences->penColor(true).rgb() == QColor("#AACCFF").rgb()
        && qAbs(preferences->markerAlpha() - 0.25) < 0.001
        && qAbs(preferences->markerColor(false).alphaF() - 0.25) < 0.01
        && qAbs(preferences->value("Board/MarkerAlpha", 0.5).toDouble() - durableMarkerAlphaBefore) < 0.001
        && preferences->value("Board/PenLineWidthIndex", 0).toInt() == durablePenWidthBefore
        && preferences->value("Board/EraserCircleWidthIndex", 1).toInt() == durableEraserWidthBefore;
    // Session free width overrides currentPenWidth() and clears cleanly on close.
    ok &= call("setToolSettings", {
        {"tool", "pen"},
        {"settings", QJsonObject{{"width", 11.5}}}
    }).value("ok").toBool()
        && preferences->hasCustomPenWidth()
        && qAbs(preferences->currentPenWidth() - 11.5) < 0.001;
    // Durable custom width is unsupported; presets remain untouched.
    const auto unsupportedDurableWidth = call("setToolSettings", {
        {"tool", "pen"},
        {"settings", QJsonObject{{"width", 9.0}}},
        {"persistence", "user"}
    });
    ok &= !unsupportedDurableWidth.value("ok").toBool()
        && unsupportedDurableWidth.value("error").toObject().value("code").toString() == "UNSUPPORTED";
    // A durable native change on marker width during the session takes effect and survives cleanup.
    const int durableMarkerWidth = (originalMarkerWidth + 2) % 3;
    preferences->setMarkerWidthIndex(durableMarkerWidth);
    ok &= preferences->markerWidthIndex() == durableMarkerWidth;
    ok &= call("triggerAction", {{"actionId", "library.setFavorite"}, {"parameters", QJsonObject{
        {"resourceId", resourceId}, {"favorite", !favorite}, {"persistence", "session"}}}}).value("ok").toBool();
    ok &= library->setFavorite(resource, favorite) && library->isInFavoriteList(resource) != favorite;
    const auto imported = call("triggerAction", {{"actionId", "library.import"}, {"parameters", QJsonObject{
        {"url", sourceUrl}, {"persistence", "session"}}}});
    const auto path = QUrl(imported.value("data").toObject().value("url").toString()).toLocalFile();
    ok &= imported.value("ok").toBool() && QFileInfo::exists(path);
    const auto tutorialCaps = call("getCapabilities", {});
    ok &= tutorialCaps.value("ok").toBool() && tutorialCaps.value("data").toObject().value("hostProfile").toString() == "tutorial";
    const auto silentDelete = call("deletePage", {{"documentId", board->selectedDocument()->uuid().toString(QUuid::WithoutBraces)},
        {"pageId", board->activeScene()->uuid().toString(QUuid::WithoutBraces)},
        {"expectedRevision", "00000000-0000-0000-0000-000000000000"}, {"confirmation", "none"}});
    ok &= !silentDelete.value("ok").toBool()
        && silentDelete.value("error").toObject().value("code").toString() == "PERMISSION_DENIED";

    // Switching active tabs on a multi-tab dock palette emits panelChanged with origin "api".
    if (auto* rightPalette = board->paletteManager() ? board->paletteManager()->rightPalette() : nullptr)
    {
        UBDockPaletteWidget* downloadTab = nullptr;
        for (UBDockPaletteWidget* widget : rightPalette->GetWidgetsList())
        {
            if (widget && widget->name() == "DownloadWidget")
            {
                downloadTab = widget;
                break;
            }
        }
        ok &= downloadTab != nullptr;
        if (downloadTab)
        {
            const bool originalExpanded = rightPalette->isExpanded();
            QJsonObject lastPanelEvent;
            const auto panelConn = connect(&api, &UBOpenBoardAPI::eventPublished, &api,
                [&lastPanelEvent](const QJsonObject& event)
                {
                    if (event.value("type").toString() == "panelChanged")
                    {
                        lastPanelEvent = event;
                    }
                });
            rightPalette->onShowTabWidget(downloadTab);
            const auto switched = call("setPanel", {{"panelId", "right"}, {"tab", "DownloadWidget"}});
            const auto switchedData = switched.value("data").toObject();
            ok &= switched.value("ok").toBool()
                && switchedData.value("activeTab").toString() == "DownloadWidget"
                && switchedData.value("visible").toBool() == originalExpanded
                && switchedData.value("tabs").toArray().contains("DownloadWidget")
                && switchedData.value("tabs").toArray().contains("FeaturesWidget")
                && lastPanelEvent.value("origin").toString() == "api"
                && lastPanelEvent.value("data").toObject().value("right").toObject().value("activeTab").toString() == "DownloadWidget";
            const auto backToFeatures = call("setPanel", {
                {"panelId", "right"}, {"visible", !originalExpanded}, {"tab", "FeaturesWidget"}
            });
            const auto backData = backToFeatures.value("data").toObject();
            ok &= backToFeatures.value("ok").toBool()
                && backData.value("activeTab").toString() == "FeaturesWidget"
                && backData.value("visible").toBool() == !originalExpanded;
            rightPalette->setExpanded(originalExpanded);
            rightPalette->onHideTabWidget(downloadTab);
            rightPalette->setActiveTab("FeaturesWidget");
            disconnect(panelConn);
            const auto hiddenTab = call("setPanel", {{"panelId", "right"}, {"tab", "DownloadWidget"}});
            ok &= !hiddenTab.value("ok").toBool()
                && hiddenTab.value("error").toObject().value("code").toString() == "UNAVAILABLE";
        }
    }

    const auto widgetScope = std::make_shared<UBAPIWorkScope>();
    widgetScope->adoptDocument(UBDocument::getDocument(board->selectedDocument()));
    UBOpenBoardAPI widgetApi(widgetScope, nullptr, UBAPIHostProfile::WidgetPage);
    QJsonObject widgetResult;
    connect(&widgetApi, &UBAPIRequestDispatcher::requestFinished, &widgetApi,
            [&widgetResult](const QString&, const QJsonObject& value) { widgetResult = value; });
    int widgetSerial = 0;
    const auto callWidget = [&](const QString& method, const QJsonObject& args) {
        widgetResult = {};
        widgetApi.execute(widgetApi.connectionId() + ":" + QString::number(++widgetSerial), method, args.toVariantMap());
        return widgetResult;
    };
    const auto widgetCaps = callWidget("getCapabilities", {});
    const auto widgetCapsData = widgetCaps.value("data").toObject();
    const auto widgetActions = widgetCapsData.value("actions").toObject();
    const auto widgetToolCaps = widgetCapsData.value("toolSettings").toObject();
    const auto widgetPenPersistence = widgetToolCaps.value("pen").toObject().value("persistence").toArray();
    ok &= widgetCaps.value("ok").toBool()
        && widgetCapsData.value("hostProfile").toString() == "widget-page"
        && !widgetCapsData.value("methods").toArray().contains("deletePage")
        && widgetCapsData.value("methods").toArray().contains("getWidgetContext")
        && widgetPenPersistence.size() == 1 && widgetPenPersistence.at(0).toString() == "session"
        && widgetActions.size() == 1 && widgetActions.contains("library.showMetadata")
        && !widgetActions.contains("web.show");
    const auto deniedUserToolSettings = callWidget("setToolSettings", {
        {"tool", "pen"},
        {"settings", QJsonObject{{"presetIndex", 2}}},
        {"persistence", "user"}
    });
    ok &= !deniedUserToolSettings.value("ok").toBool()
        && deniedUserToolSettings.value("error").toObject().value("code").toString() == "PERMISSION_DENIED";
    const int widgetSessionPenWidth = (sessionPenWidth + 1) % 3;
    ok &= callWidget("setToolSettings", {
        {"tool", "pen"},
        {"settings", QJsonObject{{"presetIndex", widgetSessionPenWidth}}}
    }).value("ok").toBool()
        && preferences->penWidthIndex() == widgetSessionPenWidth
        && preferences->value("Board/PenLineWidthIndex", 0).toInt() == durablePenWidthBefore;
    const auto deniedMode = callWidget("setMode", {{"mode", "documents"}});
    ok &= !deniedMode.value("ok").toBool()
        && deniedMode.value("error").toObject().value("code").toString() == "PERMISSION_DENIED";
    const auto deniedAction = callWidget("triggerAction", {{"actionId", "document.create"}, {"parameters", QJsonObject{}}});
    ok &= !deniedAction.value("ok").toBool()
        && deniedAction.value("error").toObject().value("code").toString() == "PERMISSION_DENIED";
    const auto deniedWebShow = callWidget("triggerAction", {
        {"actionId", "web.show"},
        {"parameters", QJsonObject{{"url", "https://example.org"},
                                   {"area", QJsonObject{{"x", 0}, {"y", 0}, {"width", 100}, {"height", 100}}}}}
    });
    ok &= !deniedWebShow.value("ok").toBool()
        && deniedWebShow.value("error").toObject().value("code").toString() == "PERMISSION_DENIED";
    widgetApi.close();
    ok &= preferences->hasCustomPenWidth() && qAbs(preferences->currentPenWidth() - 11.5) < 0.001;

    // A page widget reads and edits only the page that contains it.
    {
        const auto document = UBDocument::getDocument(board->selectedDocument());
        const QString documentId = board->selectedDocument()->uuid().toString(QUuid::WithoutBraces);
        const QUuid shown = board->activeScene()->uuid();
        QUuid other;
        for (int index = 0; index < document->pageCount() && other.isNull(); ++index)
        {
            if (document->toc()->uuid(index) != shown)
            {
                other = document->toc()->uuid(index);
            }
        }
        const auto pageScope = std::make_shared<UBAPIWorkScope>();
        pageScope->setScopedDocument(document, shown);
        UBOpenBoardAPI pageApi(pageScope, nullptr, UBAPIHostProfile::WidgetPage);
        QJsonObject pageResult;
        connect(&pageApi, &UBAPIRequestDispatcher::requestFinished, &pageApi,
                [&pageResult](const QString&, const QJsonObject& value) { pageResult = value; });
        int pageSerial = 0;
        const auto callPage = [&pageApi, &pageResult, &pageSerial](const QString& method, const QJsonObject& args)
        {
            pageResult = {};
            pageApi.execute(pageApi.connectionId() + ":" + QString::number(++pageSerial), method, args.toVariantMap());
            return pageResult;
        };
        const auto code = [](const QJsonObject& value)
        {
            return value.value("error").toObject().value("code").toString();
        };
        const auto onPage = [&documentId](const QUuid& page, QJsonObject args)
        {
            args.insert("documentId", documentId);
            args.insert("pageId", page.toString(QUuid::WithoutBraces));
            return args;
        };
        const QJsonObject text{{"text", "scope"},
                               {"geometry", QJsonObject{{"x", 0}, {"y", 0}, {"width", 100}, {"height", 40}}}};
        const auto shownState = callPage("getState", {}).value("data").toObject();
        // Requesting the current tool keeps the board unchanged should the refusal below fail.
        const QString tool = shownState.value("tool").toString();
        ok &= !other.isNull() && shownState.value("selection").isArray();
        ok &= callPage("getObjects", onPage(shown, {})).value("ok").toBool();
        ok &= code(callPage("getObjects", onPage(other, {}))) == "NOT_FOUND";
        ok &= code(callPage("addText", onPage(other, text))) == "NOT_FOUND";
        ok &= code(callPage("addStroke", onPage(other, {{"points", QJsonArray{
            QJsonObject{{"x", 0}, {"y", 0}}, QJsonObject{{"x", 20}, {"y", 20}}}}}))) == "NOT_FOUND";
        // A widget may lock objects, but only internal hosts unlock them.
        const auto shapeOperations = callPage("getCapabilities", {}).value("data").toObject().value("objectDescriptors")
            .toObject().value("shape").toObject().value("operations").toArray();
        ok &= shapeOperations.contains("lock") && !shapeOperations.contains("unlock");
        const QJsonObject unlock{{"objectId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                                 {"changes", QJsonObject{{"locked", false}}}};
        ok &= code(callPage("updateObject", onPage(shown, unlock))) == "PERMISSION_DENIED";
        ok &= code(callPage("updateObjects", onPage(shown, {{"updates", QJsonArray{unlock}}}))) == "PERMISSION_DENIED";
        ok &= code(callPage("setSelection", onPage(other, {{"objectIds", QJsonArray{}}}))) == "NOT_FOUND";
        ok &= code(callPage("groupObjects", onPage(other, {{"objectIds", QJsonArray{
            QUuid::createUuid().toString(QUuid::WithoutBraces),
            QUuid::createUuid().toString(QUuid::WithoutBraces)}}}))) == "NOT_FOUND";
        ok &= code(callPage("ungroupObject", onPage(other, {{"objectId",
            QUuid::createUuid().toString(QUuid::WithoutBraces)}}))) == "NOT_FOUND";
        ok &= code(callPage("removeObjects", onPage(other, {{"objectIds", QJsonArray{QUuid::createUuid().toString(QUuid::WithoutBraces)}}}))) == "NOT_FOUND";
        ok &= code(callPage("updateObjects", onPage(other, {{"updates", QJsonArray{unlock}}}))) == "NOT_FOUND";
        const QJsonObject batchText{{"type", "text"}, {"text", "scope"},
                                    {"geometry", QJsonObject{{"x", 0}, {"y", 0}, {"width", 100}, {"height", 40}}}};
        ok &= code(callPage("addObjects", onPage(other, {{"objects", QJsonArray{batchText}}}))) == "NOT_FOUND";
        ok &= code(callPage("setBackground", onPage(other, {{"type", "crossed"}, {"gridSize", 40}}))) == "NOT_FOUND";
        ok &= code(callPage("setView", onPage(other, {{"fit", "page"}}))) == "NOT_FOUND";
        ok &= code(callPage("setPanel", {{"panelId", "right"}, {"visible", true}})) == "PERMISSION_DENIED";
        // A widget whose page is not shown can neither switch tools nor read the shown page.
        pageScope->setScopedDocument(document, other);
        ok &= code(callPage("setTool", {{"tool", tool.isEmpty() ? "pen" : tool}})) == "CONTEXT_CHANGED";
        ok &= callPage("getState", {}).value("data").toObject().value("selection").isNull();
        ok &= code(callPage("getObjects", onPage(shown, {}))) == "NOT_FOUND";
        ok &= callPage("getObjects", onPage(other, {})).value("ok").toBool();
        // Without a page, as for a tool widget, the whole document is reachable.
        pageScope->setScopedDocument(document);
        ok &= callPage("getObjects", onPage(shown, {})).value("ok").toBool();
        pageApi.close();
    }

    // Verify StartupHints and LibrarySearch minimal profiles.
    {
        UBOpenBoardAPI hintsApi(std::make_shared<UBAPIWorkScope>(), nullptr, UBAPIHostProfile::StartupHints);
        QJsonObject hintsRes;
        connect(&hintsApi, &UBAPIRequestDispatcher::requestFinished, &hintsApi,
                [&hintsRes](const QString&, const QJsonObject& value) { hintsRes = value; });
        hintsApi.execute(hintsApi.connectionId() + ":1", "getCapabilities", QVariantMap{});
        const auto hintsMethods = hintsRes.value("data").toObject().value("methods").toArray();
        ok &= hintsRes.value("ok").toBool() && !hintsMethods.contains("setTool") && !hintsMethods.contains("triggerAction");
        hintsApi.execute(hintsApi.connectionId() + ":2", "setTool", QVariantMap{{"tool", "pen"}});
        ok &= !hintsRes.value("ok").toBool() && hintsRes.value("error").toObject().value("code").toString() == "PERMISSION_DENIED";
        hintsApi.close();

        UBOpenBoardAPI searchApi(std::make_shared<UBAPIWorkScope>(), nullptr, UBAPIHostProfile::LibrarySearch);
        QJsonObject searchRes;
        connect(&searchApi, &UBAPIRequestDispatcher::requestFinished, &searchApi,
                [&searchRes](const QString&, const QJsonObject& value) { searchRes = value; });
        searchApi.execute(searchApi.connectionId() + ":1", "getCapabilities", QVariantMap{});
        const auto searchActions = searchRes.value("data").toObject().value("actions").toObject();
        ok &= searchRes.value("ok").toBool() && searchActions.size() == 1 && searchActions.contains("library.showMetadata");
        searchApi.execute(searchApi.connectionId() + ":2", "setTool", QVariantMap{{"tool", "pen"}});
        ok &= !searchRes.value("ok").toBool() && searchRes.value("error").toObject().value("code").toString() == "PERMISSION_DENIED";
        searchApi.close();
    }

    // Verify S1 (zip-slip), S2 (UNC and special device files) and symlink export confinement.
    QTemporaryDir securityDir(UBApplicationProfile::current()->path("temporary/security-XXXXXX"));
    if (securityDir.isValid())
    {
        const QString zipPath = securityDir.filePath("slip.wgt");
        QuaZip zip(zipPath);
        bool zipCreated = zip.open(QuaZip::mdCreate);
        if (zipCreated)
        {
            QuaZipFile entry(&zip);
            zipCreated = entry.open(QIODevice::WriteOnly, QuaZipNewInfo("../escaped.txt"));
            if (zipCreated)
            {
                entry.write("blocked");
                entry.close();
            }
            zip.close();
        }
        const QDir targetDir(securityDir.filePath("extract"));
        ok &= zipCreated
            && !UBFileSystemUtils::expandZipToDir(QFile(zipPath), targetDir)
            && !QFileInfo::exists(securityDir.filePath("escaped.txt"));

        const QString authorizedDir = securityDir.filePath("authorized");
        const QString outsideDir = securityDir.filePath("outside");
        ok &= QDir().mkpath(authorizedDir) && QDir().mkpath(outsideDir);
        UBAPIWorkScope exportScope;
        exportScope.authorizeDestination(authorizedDir);
        ok &= exportScope.isDestinationAuthorized(authorizedDir + "/ok.pdf");
#ifdef Q_OS_UNIX
        const QString escapeLink = authorizedDir + "/link";
        if (QFile::link(outsideDir, escapeLink))
        {
            ok &= !exportScope.isDestinationAuthorized(escapeLink + "/escaped.pdf");
        }
        const auto specialRead = call("addObject", {
            {"documentId", board->selectedDocument()->uuid().toString(QUuid::WithoutBraces)},
            {"pageId", board->activeScene()->uuid().toString(QUuid::WithoutBraces)},
            {"source", QJsonObject{{"url", "file:///dev/zero"}}},
            {"geometry", QJsonObject{{"x", 0}, {"y", 0}}}
        });
        ok &= !specialRead.value("ok").toBool()
            && specialRead.value("error").toObject().value("code").toString() == "IO_ERROR";
#endif
        const auto uncRead = call("addObject", {
            {"documentId", board->selectedDocument()->uuid().toString(QUuid::WithoutBraces)},
            {"pageId", board->activeScene()->uuid().toString(QUuid::WithoutBraces)},
            {"source", QJsonObject{{"url", "file://server/share/image.png"}}},
            {"geometry", QJsonObject{{"x", 0}, {"y", 0}}}
        });
        ok &= !uncRead.value("ok").toBool()
            && uncRead.value("error").toObject().value("code").toString() == "INVALID_ARGUMENT";

        // Verify C3 widget services, file confinement, and WidgetHtml web overlay.
        const QString wgtPath = UBGraphicsW3CWidgetItem::createHtmlWrapperInDir(
            QStringLiteral("<p>widget check</p>"), QDir(securityDir.path()), QSize(320, 240), QStringLiteral("check"));
        ok &= !wgtPath.isEmpty();
        if (!wgtPath.isEmpty())
        {
            const QString objFile = wgtPath + "/objects/sample.txt";
            ok &= QDir().mkpath(wgtPath + "/objects");
            {
                QFile f(objFile);
                ok &= f.open(QIODevice::WriteOnly) && f.write("ok") == 2;
            }
            const QString outsideSecret = securityDir.filePath("outside-secret.txt");
            {
                QFile f(outsideSecret);
                ok &= f.open(QIODevice::WriteOnly) && f.write("keep") == 4;
            }
            UBGraphicsW3CWidgetItem testWidget(QUrl::fromLocalFile(wgtPath));
            UBWebEngineView overlayView;
            overlayView.resize(400, 300);
            UBOpenBoardAPI htmlApi(std::make_shared<UBAPIWorkScope>(), nullptr, UBAPIHostProfile::WidgetHtml);
            UBAPIWidgetHost host;
            host.widgetItem = &testWidget;
            host.webView = &overlayView;
            host.placement = QStringLiteral("page");
            htmlApi.setWidgetHost(std::move(host));
            QJsonObject htmlRes;
            connect(&htmlApi, &UBAPIRequestDispatcher::requestFinished, &htmlApi,
                    [&htmlRes](const QString&, const QJsonObject& value) { htmlRes = value; });
            int htmlSeq = 0;
            const auto callHtml = [&](const QString& method, const QJsonObject& args) {
                htmlRes = {};
                htmlApi.execute(htmlApi.connectionId() + ":" + QString::number(++htmlSeq), method, args.toVariantMap());
                return htmlRes;
            };
            const auto ctx = callHtml("getWidgetContext", {});
            ok &= ctx.value("ok").toBool() && ctx.value("data").toObject().value("name").toString() == "check";
            ok &= callHtml("setWidgetData", {{"key", "k1"}, {"value", "v1"}}).value("ok").toBool();
            const auto got = callHtml("getWidgetData", {{"key", "k1"}});
            ok &= got.value("ok").toBool() && got.value("data").toObject().value("value").toString() == "v1";
            ok &= callHtml("setWidgetData", {{"key", "k1"}, {"value", QJsonValue::Null}}).value("ok").toBool();
            const auto deleted = callHtml("getWidgetData", {{"key", "k1"}});
            ok &= deleted.value("ok").toBool() && !deleted.value("data").toObject().value("exists").toBool();
            // Reject parent traversal and config.xml deletion; allow removing objects/sample.txt.
            ok &= !callHtml("removeWidgetFile", {{"path", "../outside-secret.txt"}}).value("ok").toBool()
                && QFileInfo::exists(outsideSecret);
            ok &= !callHtml("removeWidgetFile", {{"path", "config.xml"}}).value("ok").toBool()
                && QFileInfo::exists(wgtPath + "/config.xml");
            ok &= callHtml("removeWidgetFile", {{"path", "objects/sample.txt"}}).value("ok").toBool()
                && !QFileInfo::exists(objFile);
            // Reject file:// and javascript: in web.show; allow https:// and web.hide.
            const QJsonObject area{{"x", 0}, {"y", 40}, {"width", 300}, {"height", 200}};
            ok &= !callHtml("triggerAction", {{"actionId", "web.show"},
                {"parameters", QJsonObject{{"url", "file:///etc/passwd"}, {"area", area}}}}).value("ok").toBool();
            ok &= !callHtml("triggerAction", {{"actionId", "web.show"},
                {"parameters", QJsonObject{{"url", "javascript:alert(1)"}, {"area", area}}}}).value("ok").toBool();
            ok &= callHtml("triggerAction", {{"actionId", "web.show"},
                {"parameters", QJsonObject{{"url", "https://example.org"}, {"area", area}}}}).value("ok").toBool();
            ok &= callHtml("triggerAction", {{"actionId", "web.show"},
                {"parameters", QJsonObject{{"area", QJsonObject{{"x", 0}, {"y", 50}, {"width", 300}, {"height", 180}}}}}}).value("ok").toBool();
            ok &= callHtml("triggerAction", {{"actionId", "web.hide"}, {"parameters", QJsonObject{}}}).value("ok").toBool();
            htmlApi.close();
        }
    }
    else
    {
        ok = false;
    }

    api.close();
    ok &= setting->get().toBool() == original && library->isInFavoriteList(resource) == favorite && !QFileInfo::exists(path)
        && preferences->penWidthIndex() == originalPenWidth
        && !preferences->hasCustomPenWidth()
        && preferences->eraserWidthIndex() == originalEraserWidth
        && preferences->markerWidthIndex() == durableMarkerWidth
        && preferences->penColor(false) == originalPenLight
        && preferences->penColor(true) == originalPenDark
        && qAbs(preferences->markerAlpha() - originalMarkerAlpha) < 0.001
        && qAbs(preferences->value("Board/MarkerAlpha", 0.5).toDouble() - durableMarkerAlphaBefore) < 0.001
        && preferences->value("Board/PenLineWidthIndex", 0).toInt() == durablePenWidthBefore
        && preferences->value("Board/EraserCircleWidthIndex", 1).toInt() == durableEraserWidthBefore;
    preferences->setMarkerWidthIndex(originalMarkerWidth);
    preferences->sync();
    return {{"ok", ok}, {"message", "Session overlays, host profile permissions or temporary library resources failed."}};
}

void UBAPITestBridge::startBundledWidgetCheck()
{
    if (!UBApplicationProfile::current())
    {
        emit bundledWidgetCheckFinished({{"ok", false}, {"message", "Isolated profile required."}});
        return;
    }

    auto* board = UBApplication::boardController;
    const auto activeScene = board ? board->activeScene() : nullptr;
    const QString appsDir = UBSettings::settings()->applicationApplicationsLibraryDirectory();
    const QString htmlWidgetDir = appsDir + "/Html.wgt";
    const QString stopwatchDir = appsDir + "/Stopwatch.wgt";
    const QString colorPickerDir = appsDir + "/ColorPicker.wgt";

    if (!activeScene || !QFileInfo::exists(htmlWidgetDir + "/config.xml")
        || !QFileInfo::exists(stopwatchDir + "/config.xml")
        || !QFileInfo::exists(colorPickerDir + "/config.xml"))
    {
        emit bundledWidgetCheckFinished({{"ok", false}, {"message", "Bundled widgets directory not found."}});
        return;
    }

    struct Runner
    {
        QPointer<UBAPITestBridge> bridge;
        std::shared_ptr<UBGraphicsScene> scene;
        QString htmlDir;
        QString stopwatchDir;
        QString pickerDir;
        QPointer<QObject> guard;
        QPointer<UBGraphicsW3CWidgetItem> htmlWidget;
        QPointer<UBGraphicsW3CWidgetItem> stopwatchWidget;
        QPointer<UBGraphicsW3CWidgetItem> pickerItem;
        QPointer<UBToolWidget> toolWidget;
        int prevTool = 0;
        QColor prevPenColor;
        QColor prevMarkerColor;
        bool finished = false;

        void cleanup()
        {
            if (htmlWidget)
            {
                if (auto* del = UBGraphicsItem::Delegate(htmlWidget.data()))
                    del->remove(true);
                htmlWidget = nullptr;
            }
            if (stopwatchWidget)
            {
                if (auto* del = UBGraphicsItem::Delegate(stopwatchWidget.data()))
                    del->remove(true);
                stopwatchWidget = nullptr;
            }
            if (toolWidget)
            {
                toolWidget->hide();
                delete toolWidget.data();
                toolWidget = nullptr;
            }
            if (pickerItem)
            {
                delete pickerItem.data();
                pickerItem = nullptr;
            }
            if (guard)
            {
                guard->deleteLater();
                guard = nullptr;
            }
        }

        void finish(bool ok, const QString& message)
        {
            if (finished) return;
            finished = true;
            QString finalMessage = message;
            const bool dark = scene ? scene->isDarkBackground() : false;
            cleanup();
            if (ok && (UBSettings::settings()->penColor(dark) != prevPenColor
                       || UBSettings::settings()->markerColor(dark) != prevMarkerColor))
            {
                ok = false;
                finalMessage = QStringLiteral("Closing bundled widgets did not restore session tool colors.");
            }
            UBDrawingController::drawingController()->setStylusTool(prevTool);
            if (bridge)
                emit bridge->bundledWidgetCheckFinished({{"ok", ok}, {"message", finalMessage}});
        }
    };

    auto runner = std::make_shared<Runner>();
    runner->bridge = this;
    runner->scene = activeScene;
    runner->htmlDir = htmlWidgetDir;
    runner->stopwatchDir = stopwatchDir;
    runner->pickerDir = colorPickerDir;
    runner->guard = new QObject(this);
    runner->prevTool = UBDrawingController::drawingController()->stylusTool();
    runner->prevPenColor = UBSettings::settings()->penColor(activeScene->isDarkBackground());
    runner->prevMarkerColor = UBSettings::settings()->markerColor(activeScene->isDarkBackground());

    QTimer::singleShot(25000, runner->guard, [runner]
    {
        runner->finish(false, QStringLiteral("Live bundled widget check timed out."));
    });

    // Step 3: ColorPicker.wgt in UBToolWidget (WidgetTool profile).
    auto runColorPicker = std::make_shared<std::function<void()>>();
    *runColorPicker = [runner]
    {
        if (runner->finished) return;
        runner->pickerItem = new UBGraphicsW3CWidgetItem(QUrl::fromLocalFile(runner->pickerDir));
        runner->toolWidget = new UBToolWidget(runner->pickerItem);
        runner->toolWidget->show();
        auto* toolView = runner->toolWidget->findChild<UBWebEngineView*>();
        if (!toolView || !toolView->page())
        {
            runner->finish(false, QStringLiteral("UBToolWidget has no web view."));
            return;
        }
        auto* poll = new QTimer(runner->guard);
        poll->setInterval(50);
        auto dispatched = std::make_shared<bool>(false);
        QObject::connect(poll, &QTimer::timeout, runner->guard, [runner, poll, toolView = QPointer<UBWebEngineView>(toolView), dispatched]
        {
            if (runner->finished || !toolView || !toolView->page()) return;
            if (!*dispatched)
            {
                toolView->page()->runJavaScript(
                    "Boolean(document.readyState === 'complete' && window.openboard && window.sankore)",
                    [runner, toolView, dispatched](const QVariant& ready)
                    {
                        if (runner->finished || *dispatched || !ready.toBool() || !toolView || !toolView->page()) return;
                        *dispatched = true;
                        toolView->page()->runJavaScript(
                            "(() => {"
                            "  window.sankore.setTool('marker');"
                            "  window.sankore.setMarkerColor('#22aa44');"
                            "  return { noChannel: window.channel === undefined, noWebOverlay: window.sankore.showWebPage === undefined };"
                            "})()",
                            [runner](const QVariant& res)
                            {
                                if (runner->finished) return;
                                const QVariantMap map = res.toMap();
                                if (!map.value("noChannel").toBool() || !map.value("noWebOverlay").toBool())
                                {
                                    runner->finish(false, QStringLiteral("ColorPicker.wgt exposed channel or web overlay."));
                                }
                            });
                    });
                return;
            }
            const bool dark = runner->scene->isDarkBackground();
            if (UBDrawingController::drawingController()->stylusTool() == UBStylusTool::Marker
                && UBSettings::settings()->markerColor(dark).rgb() == QColor("#22aa44").rgb())
            {
                poll->stop();
                runner->finish(true, QStringLiteral("Html.wgt, Stopwatch.wgt and ColorPicker.wgt passed."));
            }
        });
        poll->start();
    };

    // Step 2: Stopwatch.wgt on board (WidgetPage profile).
    auto runStopwatch = std::make_shared<std::function<void()>>();
    *runStopwatch = [runner, runColorPicker]
    {
        if (runner->finished) return;
        runner->stopwatchWidget = runner->scene->addW3CWidget(QUrl::fromLocalFile(runner->stopwatchDir), QPointF(40, 40));
        if (!runner->stopwatchWidget)
        {
            runner->finish(false, QStringLiteral("Could not add Stopwatch.wgt."));
            return;
        }
        auto* poll = new QTimer(runner->guard);
        poll->setInterval(50);
        auto dispatched = std::make_shared<bool>(false);
        QObject::connect(poll, &QTimer::timeout, runner->guard, [runner, poll, dispatched, runColorPicker]
        {
            if (runner->finished || !runner->stopwatchWidget) return;
            if (!*dispatched)
            {
                if (!runner->stopwatchWidget->hasLoadedSuccessfully()) return;
                runner->stopwatchWidget->evaluateScript(
                    "Boolean(window.openboard && window.sankore && window.widget)",
                    [runner, dispatched](const QVariant& ready)
                    {
                        if (runner->finished || *dispatched || !ready.toBool() || !runner->stopwatchWidget) return;
                        *dispatched = true;
                        runner->stopwatchWidget->evaluateScript(
                            "(() => {"
                            "  window.sankore.setTool('pen');"
                            "  window.sankore.setPenColor('#112233');"
                            "  return { noChannel: window.channel === undefined, noWebOverlay: window.sankore.showWebPage === undefined };"
                            "})()",
                            [runner](const QVariant& res)
                            {
                                if (runner->finished) return;
                                const QVariantMap map = res.toMap();
                                if (!map.value("noChannel").toBool() || !map.value("noWebOverlay").toBool())
                                {
                                    runner->finish(false, QStringLiteral("Stopwatch.wgt exposed channel or web overlay."));
                                }
                            });
                    });
                return;
            }
            const bool dark = runner->scene->isDarkBackground();
            if (UBDrawingController::drawingController()->stylusTool() == UBStylusTool::Pen
                && UBSettings::settings()->penColor(dark) == QColor("#112233"))
            {
                poll->stop();
                if (auto* del = UBGraphicsItem::Delegate(runner->stopwatchWidget.data()))
                    del->remove(true);
                runner->stopwatchWidget = nullptr;
                QTimer::singleShot(0, runner->guard, [runColorPicker] { (*runColorPicker)(); });
            }
        });
        poll->start();
    };

    // Step 1: Html.wgt on board (WidgetHtml profile).
    QTimer::singleShot(0, runner->guard, [runner, runStopwatch]
    {
        if (runner->finished) return;
        runner->htmlWidget = runner->scene->addW3CWidget(QUrl::fromLocalFile(runner->htmlDir), QPointF(20, 20));
        if (!runner->htmlWidget)
        {
            runner->finish(false, QStringLiteral("Could not add Html.wgt."));
            return;
        }
        auto* poll = new QTimer(runner->guard);
        poll->setInterval(50);
        auto dispatched = std::make_shared<bool>(false);
        QObject::connect(poll, &QTimer::timeout, runner->guard, [runner, poll, dispatched, runStopwatch]
        {
            if (runner->finished || !runner->htmlWidget) return;
            if (!*dispatched)
            {
                if (!runner->htmlWidget->hasLoadedSuccessfully()) return;
                runner->htmlWidget->evaluateScript(
                    "Boolean(window.openboard && window.sankore && window.widget)",
                    [runner, dispatched](const QVariant& ready)
                    {
                        if (runner->finished || *dispatched || !ready.toBool() || !runner->htmlWidget) return;
                        *dispatched = true;
                        runner->htmlWidget->evaluateScript(
                            "(() => {"
                            "  window.sankore.setPreference('smokeKey', 'smokeVal');"
                            "  return {"
                            "    noChannel: window.channel === undefined,"
                            "    hasLang: typeof window.sankore.lang === 'string' && window.sankore.lang.length >= 2,"
                            "    hasWebOverlay: typeof window.sankore.showWebPage === 'function',"
                            "    widgetId: window.widget.id"
                            "  };"
                            "})()",
                            [runner](const QVariant& res)
                            {
                                if (runner->finished) return;
                                const QVariantMap map = res.toMap();
                                if (!map.value("noChannel").toBool() || !map.value("hasLang").toBool()
                                    || !map.value("hasWebOverlay").toBool()
                                    || map.value("widgetId").toString() != QLatin1String("http://uniboard.mnemis.com/widgets/htmleditor"))
                                {
                                    runner->finish(false, QStringLiteral("Html.wgt shim properties failed."));
                                }
                            });
                    });
                return;
            }
            if (runner->htmlWidget->preference(QStringLiteral("smokeKey")) == QLatin1String("smokeVal"))
            {
                poll->stop();
                if (auto* del = UBGraphicsItem::Delegate(runner->htmlWidget.data()))
                    del->remove(true);
                runner->htmlWidget = nullptr;
                QTimer::singleShot(0, runner->guard, [runStopwatch] { (*runStopwatch)(); });
            }
        });
        poll->start();
    });
}
