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
#include "core/UBThemeManager.h"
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
#include "gui/UBStartupHintsPalette.h"
#include "gui/UBToolWidget.h"
#include "web/simplebrowser/webpage.h"

#include <functional>

#include <QAction>
#include <QBuffer>
#include <QDataStream>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QGraphicsSceneDragDropEvent>
#include <QImage>
#include <QJsonArray>
#include <QMessageBox>
#include <QMimeData>
#include <QPixmap>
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

// Build a pre-TOC archive independently of the current document writer.
static bool writeLegacyDocument(const QString& path)
{
    QFile page(":/api-test/legacy-page.svg");
    QuaZip zip(path);
    if (!page.open(QIODevice::ReadOnly) || !zip.open(QuaZip::mdCreate))
    {
        return false;
    }
    QuaZipFile entry(&zip);
    const auto data = page.readAll();
    if (data.isEmpty() || !entry.open(QIODevice::WriteOnly, QuaZipNewInfo("page001.svg"))
        || entry.write(data) != data.size())
    {
        return false;
    }
    entry.close();
    zip.close();
    return entry.getZipError() == 0 && zip.getZipError() == 0;
}

QJsonObject UBAPITestBridge::prepareIntegrationFixtures()
{
    const auto* profile = UBApplicationProfile::current();
    if (!profile)
    {
        return {};
    }
    auto directory = std::make_shared<QTemporaryDir>(profile->path("temporary/integration-XXXXXX"));
    if (!directory->isValid())
    {
        return {};
    }
    if (mApi)
    {
        mApi->authorizeDestination(directory->path());
    }
    const auto write = [&](const QString& name, const QByteArray& data) {
        return UBFileSystemUtils::writeFileAtomically(directory->filePath(name), data);
    };
    QImage image(120, 80, QImage::Format_ARGB32);
    image.fill(QColor("#3478A6"));
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG"))
    {
        return {};
    }
    QByteArray wave;
    QDataStream audio(&wave, QIODevice::WriteOnly);
    audio.setByteOrder(QDataStream::LittleEndian);
    constexpr int samples = 8000 * 5; // 5 s of a square wave at 8 kHz, 16-bit mono.
    audio.writeRawData("RIFF", 4); audio << quint32(36 + samples * 2);
    audio.writeRawData("WAVEfmt ", 8); audio << quint32(16) << quint16(1) << quint16(1)
        << quint32(8000) << quint32(16000) << quint16(2) << quint16(16);
    audio.writeRawData("data", 4); audio << quint32(samples * 2);
    for (int index = 0; index < samples; ++index)
    {
        audio << qint16(index % 80 < 40 ? 1000 : -1000);
    }
    if (!write("image.png", png) || !write("sound.wav", wave) || !write("broken.png", "invalid image")
        || !write("page.html", "<!doctype html><title>OpenBoard API fixture</title><p>Loaded locally</p>"))
    {
        return {};
    }
    QFile seed(":/api-test/seed.html");
    if (!seed.open(QIODevice::ReadOnly))
    {
        return {};
    }
    const QString seedWidgetPath = UBGraphicsW3CWidgetItem::createHtmlWrapperInDir(
        QString::fromUtf8(seed.readAll()), QDir(directory->path()), QSize(240, 160), QStringLiteral("seed"));
    if (seedWidgetPath.isEmpty() || !writeLegacyDocument(directory->filePath("legacy.ubz")))
    {
        return {};
    }
    auto* server = new QTcpServer(this);
    if (!server->listen(QHostAddress::LocalHost))
    {
        delete server;
        return {};
    }
    // Keep the fixture directory alive until the server is destroyed.
    connect(server, &QObject::destroyed, this, [directory] {});
    connect(server, &QTcpServer::newConnection, server, [server, png] {
        while (auto* socket = server->nextPendingConnection())
        {
            auto request = std::make_shared<QByteArray>();
            auto replied = std::make_shared<bool>(false);
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, socket, [socket, png, request, replied] {
                request->append(socket->readAll());
                if (*replied || !request->contains("\r\n\r\n"))
                {
                    return;
                }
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
        {"png", url("export-page.png")}, {"openboard", url("export.ubz")}, {"legacy", url("legacy.ubz")},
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
    if (!UBApplicationProfile::current())
    {
        return false;
    }
    auto* timer = new QTimer(this);
    timer->setInterval(10);
    connect(timer, &QTimer::timeout, this, [timer] {
        for (auto* widget : QApplication::topLevelWidgets())
        {
            if (auto* dialog = qobject_cast<QFileDialog*>(widget); dialog && dialog->isVisible())
            {
                timer->stop();
                timer->deleteLater();
                dialog->reject();
                return;
            }
        }
    });
    QTimer::singleShot(5000, timer, &QObject::deleteLater);
    timer->start();
    return true;
}

bool UBAPITestBridge::insertNativeResource(const QString& resourceId)
{
    if (!UBApplicationProfile::current())
    {
        return false;
    }
    auto* board = UBApplication::boardController;
    auto* library = board->paletteManager()->featuresWidget()->getFeaturesController();
    for (const auto& feature : *library->getFeatures())
    {
        if (UBFeaturesController::resourceId(feature.getFullPath()) == resourceId)
        {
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

namespace
{
    using TestCall = std::function<QJsonObject(const QString&, const QJsonObject&)>;

    bool checkPanelEvents(UBOpenBoardAPI& api, const TestCall& call)
    {
        bool ok = true;
        auto* board = UBApplication::boardController;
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
                const auto panelConn = QObject::connect(&api, &UBOpenBoardAPI::eventPublished, &api,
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
                QObject::disconnect(panelConn);
                const auto hiddenTab = call("setPanel", {{"panelId", "right"}, {"tab", "DownloadWidget"}});
                ok &= !hiddenTab.value("ok").toBool()
                    && hiddenTab.value("error").toObject().value("code").toString() == "UNAVAILABLE";
            }
        }
        return ok;
    }

    bool checkWidgetPermissions(int sessionPenWidth, int durablePenWidthBefore)
    {
        bool ok = true;
        auto* board = UBApplication::boardController;
        auto* preferences = UBSettings::settings();
        const auto widgetScope = std::make_shared<UBAPIWorkScope>();
        widgetScope->adoptDocument(UBDocument::getDocument(board->selectedDocument()));
        UBOpenBoardAPI widgetApi(widgetScope, nullptr, UBAPIHostProfile::WidgetPage);
        QJsonObject widgetResult;
        QObject::connect(&widgetApi, &UBAPIRequestDispatcher::requestFinished, &widgetApi,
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
        return ok;
    }

    bool checkWidgetPageScope()
    {
        bool ok = true;
        auto* board = UBApplication::boardController;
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
        QObject::connect(&pageApi, &UBAPIRequestDispatcher::requestFinished, &pageApi,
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
        return ok;
    }

    bool checkMinimalProfiles()
    {
        bool ok = true;
        UBOpenBoardAPI hintsApi(std::make_shared<UBAPIWorkScope>(), nullptr, UBAPIHostProfile::StartupHints);
        QJsonObject hintsRes;
        QObject::connect(&hintsApi, &UBAPIRequestDispatcher::requestFinished, &hintsApi,
                [&hintsRes](const QString&, const QJsonObject& value) { hintsRes = value; });
        hintsApi.execute(hintsApi.connectionId() + ":1", "getCapabilities", QVariantMap{});
        const auto hintsMethods = hintsRes.value("data").toObject().value("methods").toArray();
        ok &= hintsRes.value("ok").toBool() && !hintsMethods.contains("setTool") && !hintsMethods.contains("triggerAction");
        hintsApi.execute(hintsApi.connectionId() + ":2", "setTool", QVariantMap{{"tool", "pen"}});
        ok &= !hintsRes.value("ok").toBool() && hintsRes.value("error").toObject().value("code").toString() == "PERMISSION_DENIED";
        hintsApi.close();

        UBOpenBoardAPI searchApi(std::make_shared<UBAPIWorkScope>(), nullptr, UBAPIHostProfile::LibrarySearch);
        QJsonObject searchRes;
        QObject::connect(&searchApi, &UBAPIRequestDispatcher::requestFinished, &searchApi,
                [&searchRes](const QString&, const QJsonObject& value) { searchRes = value; });
        searchApi.execute(searchApi.connectionId() + ":1", "getCapabilities", QVariantMap{});
        const auto searchActions = searchRes.value("data").toObject().value("actions").toObject();
        ok &= searchRes.value("ok").toBool() && searchActions.size() == 1 && searchActions.contains("library.showMetadata");
        searchApi.execute(searchApi.connectionId() + ":2", "setTool", QVariantMap{{"tool", "pen"}});
        ok &= !searchRes.value("ok").toBool() && searchRes.value("error").toObject().value("code").toString() == "PERMISSION_DENIED";
        searchApi.close();
        return ok;
    }

    bool checkHtmlWidget(const QTemporaryDir& securityDir)
    {
        bool ok = true;
        // Verify C3 widget services, file confinement, and WidgetHtml web overlay.
        const QString wgtPath = UBGraphicsW3CWidgetItem::createHtmlWrapperInDir(
            QStringLiteral("<p>widget check</p>"), QDir(securityDir.path()), QSize(320, 240),
            QStringLiteral("check"));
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
            testWidget.setPreference(QStringLiteral("duplicate"), QStringLiteral("available"));
            QScopedPointer<UBGraphicsW3CWidgetItem> duplicate(
                dynamic_cast<UBGraphicsW3CWidgetItem*>(testWidget.deepCopy()));
            ok &= duplicate
                && duplicate->preference(QStringLiteral("duplicate")) == QStringLiteral("available")
                && !duplicate->hasInitialLoadStarted();
            UBWebEngineView overlayView;
            overlayView.resize(400, 300);
            UBOpenBoardAPI htmlApi(std::make_shared<UBAPIWorkScope>(), nullptr, UBAPIHostProfile::WidgetHtml);
            UBAPIWidgetHost host;
            host.widgetItem = &testWidget;
            host.webView = &overlayView;
            host.placement = QStringLiteral("page");
            htmlApi.setWidgetHost(std::move(host));
            QJsonObject htmlRes;
            QObject::connect(&htmlApi, &UBAPIRequestDispatcher::requestFinished, &htmlApi,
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
            ok &= callHtml("setWidgetDropEnabled", {{"enabled", true}, {"processFileDrop", true}}).value("ok").toBool();
            const QString dropSource = securityDir.filePath("drop.png");
            QImage dropImage(4, 4, QImage::Format_ARGB32);
            dropImage.fill(Qt::blue);
            ok &= dropImage.save(dropSource, "PNG");
            const auto processDrop = [&htmlApi, &dropSource] {
                QMimeData source;
                source.setUrls({QUrl::fromLocalFile(dropSource)});
                QGraphicsSceneDragDropEvent event(QEvent::GraphicsSceneDrop);
                event.setMimeData(&source);
                const bool processed = htmlApi.processWidgetDropEvent(&event);
                if (event.mimeData() != &source)
                {
                    delete event.mimeData();
                    event.setMimeData(&source);
                }
                return processed;
            };
            const QString objectsPath = wgtPath + "/objects";
            const QString outsidePath = securityDir.filePath("drop-outside");
            ok &= QDir().rmdir(objectsPath) && QDir().mkpath(outsidePath);
#ifdef Q_OS_UNIX
            if (QFile::link(outsidePath, objectsPath))
            {
                ok &= !processDrop() && QDir(outsidePath).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty();
                ok &= QFile::remove(objectsPath);
            }
            else
            {
                ok = false;
            }
#endif
            ok &= processDrop() && QDir(objectsPath).entryList(QDir::Files).size() == 1;
            const auto firstDrop = QDir(objectsPath).entryInfoList(QDir::Files);
            ok &= processDrop() && QDir(objectsPath).entryList(QDir::Files).size() == 2;
            if (firstDrop.size() == 1)
            {
                const QFileInfo unchanged(objectsPath + "/" + firstDrop.constFirst().fileName());
                ok &= unchanged.exists() && unchanged.size() == QFileInfo(dropSource).size();
            }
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
        return ok;
    }

    bool checkFileAccess(const TestCall& call)
    {
        bool ok = true;
        auto* board = UBApplication::boardController;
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
            ok &= checkHtmlWidget(securityDir);
        }
        return ok && securityDir.isValid();
    }
}

QJsonObject UBAPITestBridge::checkSessionCleanup(const QString& resourceId, const QString& sourceUrl)
{
    if (!UBApplicationProfile::current())
    {
        return {{"ok", false}};
    }
    auto* board = UBApplication::boardController;
    auto* library = board->paletteManager()->featuresWidget()->getFeaturesController();
    QUrl resource;
    for (const auto& feature : *library->getFeatures())
    {
        if (UBFeaturesController::resourceId(feature.getFullPath()) == resourceId)
        {
            resource = feature.getFullPath();
            break;
        }
    }
    if (resource.isEmpty())
    {
        return {{"ok", false}, {"message", "The cleanup resource is missing."}};
    }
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

    ok &= checkPanelEvents(api, call);
    ok &= checkWidgetPermissions(sessionPenWidth, durablePenWidthBefore);
    ok &= checkWidgetPageScope();
    ok &= checkMinimalProfiles();
    ok &= checkFileAccess(call);
    QTemporaryDir recordingDir(UBApplicationProfile::current()->path("temporary/recording-XXXXXX"));
    const QString recordingFile = recordingDir.filePath("recording.webm");
    const bool recordingFixtureWritten = recordingDir.isValid()
        && UBFileSystemUtils::writeFileAtomically(recordingFile, QByteArray("recording"));
    QList<QJsonObject> recordingEvents;
    const auto recordingConnection = QObject::connect(&api, &UBOpenBoardAPI::eventPublished, &api,
        [&recordingEvents](const QJsonObject& event)
        {
            if (event.value("type").toString() == "operationFinished"
                && event.value("data").toObject().value("action").toString() == "recording.stop")
            {
                recordingEvents.append(event);
            }
        });
    api.mRecordingStopFile = recordingFile;
    api.handleRecordingFinished(true, recordingFile);
    ok &= recordingFixtureWritten && api.mRecordingFile.isEmpty() && api.mRecordingStopRequest.isEmpty()
        && api.mRecordingStopFile.isEmpty() && recordingEvents.isEmpty();
    api.mRecordingFile = recordingFile;
    api.handleRecordingFinished(true, recordingFile);
    ok &= api.mRecordingFile.isEmpty() && recordingEvents.size() == 1;
    QObject::disconnect(recordingConnection);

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

namespace
{
    class BundledWidgetCheck final : public QObject
    {
    public:
        explicit BundledWidgetCheck(UBAPITestBridge* bridge)
            : QObject(bridge)
            , mBridge(bridge)
            , mScene(UBApplication::boardController->activeScene())
            , mDirectory(UBApplicationProfile::current()->path("temporary/widgets-XXXXXX"))
            , mPreviousTool(UBDrawingController::drawingController()->stylusTool())
            , mPreviousTheme(UBThemeManager::instance()->isDarkMode())
            , mPen(UBSettings::settings()->penColor(mScene->isDarkBackground()))
            , mMarker(UBSettings::settings()->markerColor(mScene->isDarkBackground()))
        {
            connect(&mTimer, &QTimer::timeout, this, &BundledWidgetCheck::check);
        }

        ~BundledWidgetCheck() override
        {
            closeWidget();
        }

        void start()
        {
            QFile script(":/api-test/bundled-widget-check.js");
            if (!mDirectory.isValid() || !script.open(QIODevice::ReadOnly))
            {
                finish("Cannot prepare the bundled widget checks.");
                return;
            }
            mScript = QString::fromUtf8(script.readAll());
            next();
        }

    private:
        void closeWidget()
        {
            if (mPanel)
            {
                delete mPanel.data();
                if (UBThemeManager::instance()->isDarkMode() != mPreviousTheme)
                {
                    UBThemeManager::instance()->applyTheme(mPreviousTheme);
                }
            }
            if (mTool)
            {
                delete mTool.data();
                delete mItem.data();
            }
            else if (mItem)
            {
                if (auto* delegate = UBGraphicsItem::Delegate(mItem.data()))
                {
                    delegate->remove(true);
                }
            }
            mItem = nullptr;
        }

        void finish(QString error = {})
        {
            mTimer.stop();
            closeWidget();
            const bool dark = mScene->isDarkBackground();
            if (error.isEmpty() && (UBSettings::settings()->penColor(dark) != mPen
                                    || UBSettings::settings()->markerColor(dark) != mMarker))
            {
                error = "Closing widgets did not restore session colors.";
            }
            UBDrawingController::drawingController()->setStylusTool(mPreviousTool);
            deleteLater();
            emit mBridge->bundledWidgetCheckFinished({{"ok", error.isEmpty()}, {"message", error}});
        }

        void next()
        {
            closeWidget();
            if (mRemaining.isEmpty())
            {
                finish();
                return;
            }
            mName = mRemaining.takeFirst();
            qInfo() << "Checking bundled widget" << mName;
            mStatus = "waiting";
            mElapsed.start();
            mTimer.start(50);
            auto* settings = UBSettings::settings();
            if (mName == "StartupHints-light")
            {
                UBThemeManager::instance()->applyTheme(false);
                mPanel = new UBStartupHintsPalette(UBApplication::mainWindow);
                return;
            }
            if (mName == "Pixabay")
            {
                auto* search = new UBFeaturesWebView(UBApplication::mainWindow);
                mPanel = search;
                const auto url = QUrl::fromLocalFile(settings->userSearchDirectory() + "/Pixabay.wgs");
                search->showElement(UBFeature({}, {}, "Pixabay", url));
                return;
            }
            const QString folder = mName + ".wgt";
            QString path = settings->applicationApplicationsLibraryDirectory() + "/" + folder;
            if (mName == "Slider")
            {
                // A processed drop writes to the widget's own objects directory.
                path = mDirectory.filePath(folder);
                QImage image(4, 4, QImage::Format_RGB32);
                image.fill(Qt::blue);
                if (!UBFileSystemUtils::copyDir(settings->applicationInteractivesDirectory() + "/" + folder, path)
                    || !image.save(mDirectory.filePath("drop.png")))
                {
                    finish("Cannot prepare the Slider.wgt drop fixture.");
                    return;
                }
            }
            if (!QFileInfo::exists(path + "/config.xml"))
            {
                finish("Missing " + folder);
                return;
            }
            const auto url = QUrl::fromLocalFile(path);
            if (mName == "ColorPicker")
            {
                mItem = new UBGraphicsW3CWidgetItem(url);
                mTool = new UBToolWidget(mItem);
                mTool->show();
            }
            else
            {
                mItem = mScene->addW3CWidget(url, QPointF(40, 40));
            }
        }

        void dispatch()
        {
            const auto result = [self = QPointer<BundledWidgetCheck>(this)](const QVariant& value)
            {
                if (self)
                {
                    self->mStatus = value.isValid() ? value.toString() : QStringLiteral("waiting");
                }
            };
            if (mTool || mPanel)
            {
                QWidget* host = mPanel ? mPanel.data() : mTool.data();
                if (auto* view = host->findChild<QWebEngineView*>())
                {
                    mStatus = "pending";
                    view->page()->runJavaScript(mScript.arg(mName), result);
                }
            }
            else if (mItem && mItem->hasLoadedSuccessfully())
            {
                mStatus = "pending";
                mItem->evaluateScript(mScript.arg(mName), result);
            }
        }

        bool dropRemoved()
        {
            const QDir objects(mDirectory.filePath("Slider.wgt/objects"));
            if (!mDroppedFile.isEmpty())
            {
                return !objects.exists(mDroppedFile) && objects.entryList(QDir::Files) == mOriginalFiles;
            }
            mOriginalFiles = objects.entryList(QDir::Files);
            QMimeData source;
            source.setUrls({QUrl::fromLocalFile(mDirectory.filePath("drop.png"))});
            QGraphicsSceneDragDropEvent event(QEvent::GraphicsSceneDrop);
            event.setMimeData(&source);
            if (mItem->processDropEvent(&event))
            {
                delete event.mimeData();
                auto added = objects.entryList(QDir::Files);
                for (const auto& name : mOriginalFiles)
                {
                    added.removeAll(name);
                }
                if (added.size() != 1)
                {
                    finish("Slider.wgt did not receive exactly one new file.");
                    return false;
                }
                mDroppedFile = added.first();
            }
            return false;
        }

        bool applied()
        {
            const bool dark = mScene->isDarkBackground();
            const int tool = UBDrawingController::drawingController()->stylusTool();
            if (mName == "Stopwatch")
            {
                return tool == UBStylusTool::Pen && UBSettings::settings()->penColor(dark) == QColor("#112233");
            }
            if (mName == "ColorPicker")
            {
                return tool == UBStylusTool::Marker && UBSettings::settings()->markerColor(dark).rgb() == QColor("#22aa44").rgb();
            }
            if (mName == "Slider")
            {
                return dropRemoved();
            }
            return mItem->preference("smokeKey") == (mName == "Camera" ? "0" : "smokeVal");
        }

        void check()
        {
            // Camera.wgt can request permission after the next widget has loaded.
            auto* prompt = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (prompt && prompt->windowTitle() == WebPage::tr("Permission Request"))
            {
                prompt->reject();
                return;
            }
            if ((!mItem && !mPanel) || mElapsed.elapsed() > 15000)
            {
                finish(mName + " timed out: " + mStatus);
            }
            else if (mStatus == "waiting")
            {
                dispatch();
            }
            else if (mStatus == "sent")
            {
                if (mName == "StartupHints-light")
                {
                    // Check the live settingsChanged signal on the same page.
                    mName = "StartupHints-dark";
                    mStatus = "waiting";
                    UBThemeManager::instance()->applyTheme(true);
                }
                else if (mPanel || applied())
                {
                    next();
                }
            }
            else if (mStatus != "pending")
            {
                finish(mName + ": " + mStatus);
            }
        }

        UBAPITestBridge* mBridge;
        std::shared_ptr<UBGraphicsScene> mScene;
        QTemporaryDir mDirectory;
        const int mPreviousTool;
        const bool mPreviousTheme;
        const QColor mPen;
        const QColor mMarker;
        QStringList mRemaining{"Html", "Stopwatch", "Papier", "Camera", "Slider", "ColorPicker", "StartupHints-light", "Pixabay"};
        QString mScript;
        QString mName;
        QString mStatus;
        QPointer<UBGraphicsW3CWidgetItem> mItem;
        QPointer<UBToolWidget> mTool;
        QPointer<QWidget> mPanel;
        QTimer mTimer;
        QElapsedTimer mElapsed;
        QStringList mOriginalFiles;
        QString mDroppedFile;
    };
}

void UBAPITestBridge::startBundledWidgetCheck()
{
    if (!UBApplicationProfile::current() || !UBApplication::boardController || !UBApplication::boardController->activeScene())
    {
        emit bundledWidgetCheckFinished({{"ok", false}, {"message", "An isolated board is required."}});
        return;
    }
    auto* check = new BundledWidgetCheck(this);
    check->start();
}
