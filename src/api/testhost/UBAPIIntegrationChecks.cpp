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
#include "api/core/UBAPIWorkScope.h"
#include "api/openboard/UBOpenBoardAPI.h"
#include "board/UBBoardController.h"
#include "board/UBBoardPaletteManager.h"
#include "board/UBFeaturesController.h"
#include "core/UBApplication.h"
#include "core/UBApplicationProfile.h"
#include "core/UBSettings.h"
#include "document/UBDocument.h"
#include "domain/UBGraphicsScene.h"
#include "frameworks/UBFileSystemUtils.h"
#include "gui/UBFeaturesWidget.h"

#include <QBuffer>
#include <QDataStream>
#include <QApplication>
#include <QFile>
#include <QFileDialog>
#include <QImage>
#include <QJsonArray>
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
        {"html", url("page.html")}, {"pdf", url("export.pdf")}, {"openboard", url("export.ubz")},
        {"remote", base + "/image.png"}, {"delayed", base + "/slow.png"}};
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
    auto* setting = UBSettings::settings()->appToolBarPositionedAtTop;
    const bool original = setting->get().toBool();
    const bool favorite = library->isInFavoriteList(resource);
    bool ok = call("setSettings", {{"changes", QJsonObject{{"toolbarPosition", original ? "bottom" : "top"}}},
        {"persistence", "session"}}).value("ok").toBool();
    setting->set(original); // A durable native change must survive removal of the overlay.
    ok &= setting->get().toBool() != original;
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
    ok &= widgetCaps.value("ok").toBool()
        && widgetCapsData.value("hostProfile").toString() == "widget-page"
        && !widgetCapsData.value("methods").toArray().contains("deletePage")
        && widgetCapsData.value("actions").toObject().isEmpty();
    const auto deniedMode = callWidget("setMode", {{"mode", "documents"}});
    ok &= !deniedMode.value("ok").toBool()
        && deniedMode.value("error").toObject().value("code").toString() == "PERMISSION_DENIED";
    const auto deniedAction = callWidget("triggerAction", {{"actionId", "document.create"}, {"parameters", QJsonObject{}}});
    ok &= !deniedAction.value("ok").toBool()
        && deniedAction.value("error").toObject().value("code").toString() == "PERMISSION_DENIED";
    widgetApi.close();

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
    }
    else
    {
        ok = false;
    }

    api.close();
    ok &= setting->get().toBool() == original && library->isInFavoriteList(resource) == favorite && !QFileInfo::exists(path);
    return {{"ok", ok}, {"message", "Session overlays, host profile permissions or temporary library resources failed."}};
}
