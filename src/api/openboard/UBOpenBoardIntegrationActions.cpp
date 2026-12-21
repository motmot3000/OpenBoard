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
#include "board/UBFeaturesController.h"
#include "core/UBApplication.h"
#include "core/UBApplicationController.h"
#include "core/UBDisplayManager.h"
#include "core/UBSettings.h"
#include "desktop/UBCustomCaptureWindow.h"
#include "domain/UBGraphicsMediaItem.h"
#include "domain/UBGraphicsMediaItemDelegate.h"
#include "domain/UBGraphicsScene.h"
#include "domain/UBGraphicsWidgetItem.h"
#include "domain/UBSceneContentChange.h"
#include "board/UBBoardView.h"
#include "gui/UBMainWindow.h"
#include "podcast/UBPodcastController.h"
#include "web/UBWebController.h"
#include "web/simplebrowser/browserwindow.h"
#include "web/simplebrowser/webview.h"

#include <QBuffer>
#include "frameworks/UBFileSystemUtils.h"
#include <QTemporaryDir>
#include <QTimer>

namespace {
const QString stopCamera = "(() => { const v = document.querySelector('video'); if (!v || !v.srcObject) return true; const tracks = v.srcObject.getTracks(); tracks.forEach(t => t.stop()); v.srcObject = null; return tracks.every(t => t.readyState === 'ended'); })()";
bool webUrl(const QUrl& url)
{
    return url.isValid() && ((url.scheme() == "https" || url.scheme() == "http") ? !url.host().isEmpty() : url.isLocalFile());
}
}

void UBOpenBoardAPI::registerIntegrationActions()
{
    using namespace UBAPIValue;
    const auto objectTarget = objectSchema({{"documentId", string()}, {"pageId", string()}, {"objectId", string()}},
                                          {"documentId", "pageId", "objectId"});
    const auto objectResult = objectSchema({{"object", QJsonObject{{"type", "object"}, {"additionalProperties", true}}}}, {"object"});
    for (const QString& action : {QString("media.play"), QString("media.pause"), QString("media.stop")}) {
        registerAction(action, objectTarget, [this, action](const QString& id, const QJsonObject& args) {
            const auto scene = requireScene(id, args.value("documentId").toString(), args.value("pageId").toString(), true);
            if (!scene) return;
            auto* item = requireObject(id, scene, args.value("objectId").toString());
            if (!item) return;
            QPointer<UBGraphicsMediaItem> media = dynamic_cast<UBGraphicsMediaItem*>(item);
            if (!media) { fail(id, "UNSUPPORTED", "The object is not an audio or video player."); return; }
            auto* operation = new QTimer(this);
            auto done = std::make_shared<bool>(false);
            const auto valid = mScope->pageGuard(QUuid(args.value("documentId").toString()), scene->uuid());
            const auto complete = [this, id, scene, media, operation, done, valid, action](bool timeout = false) {
                if (*done || isClosed()) return;
                const bool changed = !valid() || !media || media->scene() != scene || UBApplication::boardController->activeScene() != scene;
                const bool failed = media && media->player()->error() != QMediaPlayer::NoError;
                const bool reached = media && (action == "media.play"    ? media->isPlaying()
                                               : action == "media.pause" ? media->isPaused()
                                                                         : media->playerState() == QMediaPlayer::StoppedState);
                if (!changed && !failed && !timeout && !reached) return;
                *done = true;
                operation->deleteLater();
                if (changed) { fail(id, "CONTEXT_CHANGED", "The target media is no longer active."); return; }
                if (failed || timeout) { fail(id, "IO_ERROR", "The player could not reach the requested state."); return; }
                scene->notifyContentChange();
                scene->flushContentChanges();
                finish(id, QJsonObject{{"object", UBAPIObjectObserver::capture(*scene).objects.value(media->uuid().toString(QUuid::WithoutBraces))}});
            };
            // Listen only once the request is committed: a state reached synchronously is reported
            // by mediaStateChanged before the request completes.
            {
                UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
                if (action == "media.play")
                {
                    media->play();
                }
                else if (action == "media.pause")
                {
                    media->pause();
                }
                else
                {
                    media->stop();
                }
            }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            connect(media->player(), &QMediaPlayer::playbackStateChanged, operation, [complete] { complete(); });
            connect(media->player(), &QMediaPlayer::errorOccurred, operation, [complete] { complete(); });
#else
            connect(media->player(), &QMediaPlayer::stateChanged, operation, [complete] { complete(); });
            connect(media->player(), QOverload<QMediaPlayer::Error>::of(&QMediaPlayer::error), operation, [complete] { complete(); });
#endif
            connect(this, &UBAPIRequestDispatcher::closed, operation, &QObject::deleteLater);
            connect(operation, &QTimer::timeout, operation, [complete] { complete(true); });
            operation->setSingleShot(true);
            operation->start(15000);
            complete();
        },
            objectResult);
    }

    const auto requireMedia = [this](const QString& id, const QJsonObject& args) -> UBGraphicsMediaItem*
    {
        const auto scene = requireScene(id, args.value("documentId").toString(), args.value("pageId").toString(), true);
        if (!scene)
        {
            return nullptr;
        }
        auto* item = requireObject(id, scene, args.value("objectId").toString());
        if (!item)
        {
            return nullptr;
        }
        auto* media = dynamic_cast<UBGraphicsMediaItem*>(item);
        if (!media)
        {
            fail(id, "UNSUPPORTED", "The object is not an audio or video player.");
        }
        return media;
    };
    const auto mediaObject = [](UBGraphicsMediaItem* media)
    {
        return QJsonObject{{"object", UBAPIObjectObserver::capture(*media->scene()).objects.value(media->uuid().toString(QUuid::WithoutBraces))}};
    };
    registerAction("media.seek", objectSchema({{"documentId", string()}, {"pageId", string()}, {"objectId", string()},
        {"position", QJsonObject{{"type", "number"}, {"minimum", 0}}}}, {"documentId", "pageId", "objectId", "position"}),
        [this, requireMedia, mediaObject](const QString& id, const QJsonObject& args)
        {
            auto* media = requireMedia(id, args);
            if (!media)
            {
                return;
            }
            if (!media->isMediaSeekable())
            {
                fail(id, "UNSUPPORTED", "The media cannot be sought.");
                return;
            }
            const double position = args.value("position").toDouble();
            if (position > media->mediaDuration())
            {
                fail(id, "OUT_OF_RANGE", "The position is beyond the end of the media.");
                return;
            }
            media->setMediaPos(static_cast<qint64>(position));
            finish(id, mediaObject(media));
        },
        objectResult);
    registerAction("media.mute", objectSchema({{"documentId", string()}, {"pageId", string()}, {"objectId", string()},
        {"muted", boolean()}}, {"documentId", "pageId", "objectId", "muted"}),
        [this, requireMedia, mediaObject](const QString& id, const QJsonObject& args)
        {
            auto* media = requireMedia(id, args);
            if (!media)
            {
                return;
            }
            // Same effect as the mute button of the media toolbar, whose icon follows.
            media->setMute(args.value("muted").toBool());
            if (auto* delegate = dynamic_cast<UBGraphicsMediaItemDelegate*>(media->Delegate()))
            {
                delegate->toggleMute();
            }
            finish(id, mediaObject(media));
        },
        objectResult);

    registerAction("capture.start", objectSchema({{"documentId", string()}, {"pageId", string()},
        {"source", enumeration({"board", "desktop"})}, {"selection", enumeration({"full", "region"})},
        {"destination", enumeration({"page", "library"})}, {"geometry", frameSchema()},
        {"persistence", enumeration({"session", "user"})}},
        {"documentId", "pageId", "source", "selection", "destination", "geometry"}),
        [this](const QString& id, const QJsonObject& args) {
        const auto scene = requireScene(id, args.value("documentId").toString(), args.value("pageId").toString(), true);
        if (!scene) return;
        if (args.value("destination") == "library" && !args.contains("persistence")) {
            fail(id, "INVALID_ARGUMENT", "Library capture requires persistence."); return;
        }
        if (args.value("source") == "desktop" && modeName() != "desktop") {
            fail(id, "UNAVAILABLE", "Select desktop mode before capturing the desktop."); return;
        }
        const auto valid = mScope->pageGuard(QUuid(args.value("documentId").toString()), scene->uuid());
        const auto insert = [this, id, args, scene, valid](const QPixmap& pixmap) {
            if (isClosed()) return;
            if (!valid() || UBApplication::boardController->activeScene() != scene) {
                fail(id, "CONTEXT_CHANGED", "The capture target changed."); return;
            }
            if (pixmap.isNull()) { fail(id, "CANCELLED", "No image was captured."); return; }
            QByteArray bytes;
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::WriteOnly);
            if (!pixmap.save(&buffer, "PNG")) { fail(id, "IO_ERROR", "The capture could not be encoded."); return; }
            if (args.value("destination") == "library") {
                importLibraryResource(id, {}, bytes, "Capture.png", UBFeaturesController::picturesPath, args.value("persistence").toString());
            } else {
                QTemporaryDir temporary;
                const QString path = temporary.filePath("capture.png");
                if (!temporary.isValid() || !UBFileSystemUtils::writeFileAtomically(path, bytes))
                {
                    fail(id, "IO_ERROR", "The capture could not be stored.");
                    return;
                }
                auto parameters = args;
                parameters.insert("source", QJsonObject{{"url", QUrl::fromLocalFile(path).toString()}});
                addResource(id, parameters);
            }
        };
        const auto captured = [guard = QPointer<UBOpenBoardAPI>(this), id, args, insert]
                              (const QPixmap& pixmap, const QRect& sourceGeometry) {
            if (!guard || guard->isClosed()) return;
            if (pixmap.isNull()) { guard->fail(id, "UNAVAILABLE", "Screen capture is unavailable or was denied."); return; }
            if (args.value("selection") == "full") { insert(pixmap); return; }
            auto* window = new UBCustomCaptureWindow;
            window->setAttribute(Qt::WA_DeleteOnClose);
            connect(guard, &UBAPIRequestDispatcher::closed, window, &QDialog::reject);
            connect(guard, &QObject::destroyed, window, &QDialog::reject);
            connect(window, &QDialog::finished, guard, [window, insert](int result) {
                insert(result == QDialog::Accepted ? window->getSelectedPixmap() : QPixmap());
            });
            window->start(pixmap, sourceGeometry);
        };
        if (args.value("source") == "board")
        {
            auto* viewport = UBApplication::boardController->controlView()->viewport();
            const QRect geometry(viewport->mapToGlobal(QPoint(0, 0)), viewport->size());
            captured(viewport->grab(), geometry);
        }
        else
        {
            const QRect geometry = UBApplication::displayManager->screenGeometry(ScreenRole::Control);
            UBApplication::displayManager->grab(ScreenRole::Control,
                                               [captured, geometry](const QPixmap& pixmap) { captured(pixmap, geometry); });
        }
    },
        objectSchema({{"object", QJsonObject{{"type", "object"}, {"additionalProperties", true}}}, {"sequence", number()},
                      {"resourceId", string()}, {"url", string()}, {"name", string()}, {"categoryId", string()},
                      {"persistence", string()}}));

    const auto webAvailability = [] {
        QJsonObject availability{{"supported", true}, {"available", UBApplication::webController != nullptr}};
        if (!availability.value("available").toBool()) availability.insert("reason", "The Web browser is unavailable.");
        return availability;
    };
    const auto libraryResult = objectSchema({{"resourceId", string()}, {"url", string()}, {"name", string()},
        {"categoryId", string()}, {"persistence", string()}},
        {"resourceId", "url", "name", "categoryId", "persistence"});

    registerAction("web.open", objectSchema({{"url", string()}}, {"url"}), [this](const QString& id, const QJsonObject& args) {
        const QUrl url(args.value("url").toString());
        if (!webUrl(url)) { fail(id, "INVALID_ARGUMENT", "Use an absolute file, HTTP or HTTPS URL."); return; }
        auto* controller = UBApplication::webController;
        if (!controller) { fail(id, "UNAVAILABLE", "The Web browser is unavailable."); return; }
        QPointer<WebView> tab = controller->createNewTab();
        if (!tab) { fail(id, "UNAVAILABLE", "A browser tab could not be created."); return; }
        auto* operation = new QTimer(this);
        auto done = std::make_shared<bool>(false);
        const auto complete = [this, id, operation, done, tab](bool loaded) {
            if (*done || isClosed()) return;
            *done = true;
            operation->deleteLater();
            if (!mScope->isValid() || !tab) { fail(id, "CANCELLED", "The browser operation was closed."); return; }
            if (!loaded) { fail(id, "IO_ERROR", "The Web page could not be loaded."); return; }
            finish(id, QJsonObject{{"url", tab->url().toString()}, {"title", tab->title()}, {"loaded", true}});
        };
        connect(tab, &QWebEngineView::loadFinished, operation, complete);
        connect(tab, &QObject::destroyed, operation, [complete] { complete(false); });
        connect(this, &UBAPIRequestDispatcher::closed, operation, &QObject::deleteLater);
        connect(operation, &QTimer::timeout, operation, [complete] { complete(false); });
        operation->setSingleShot(true);
        operation->start(60000);
        tab->load(url);
    },
        objectSchema({{"url", string()}, {"title", string()}, {"loaded", boolean()}}, {"url", "title", "loaded"}),
        webAvailability);

    registerAction("web.addApplication", objectSchema({{"url", string()}, {"name", string()},
        {"persistence", enumeration({"session", "user"})}}, {"url", "name", "persistence"}),
        [this](const QString& id, const QJsonObject& args) {
        const QUrl url(args.value("url").toString());
        const QString name = args.value("name").toString().trimmed();
        if (!webUrl(url) || !UBFileSystemUtils::isValidFileName(name))
        {
            fail(id, "INVALID_ARGUMENT", "Supply a valid URL and file name.");
            return;
        }
        QTemporaryDir temporary;
        const QString html = "<iframe src=\"" + url.toString().toHtmlEscaped() + "\" style=\"position:fixed;inset:0;width:100%;height:100%;border:0\"></iframe>";
        const QString folder = UBGraphicsW3CWidgetItem::createHtmlWrapperInDir(html, QDir(temporary.path()), QSize(800, 600), name);
        if (!temporary.isValid() || folder.isEmpty()) { fail(id, "IO_ERROR", "The Web application could not be created."); return; }
        importLibraryResource(id, QUrl::fromLocalFile(folder), {}, name + ".wgt", UBFeaturesController::appPath, args.value("persistence").toString());
    },
        libraryResult);

    const auto recordingAvailability = [] {
        QJsonObject availability{{"supported", true}, {"available", UBPodcastController::instance() != nullptr}};
        if (!availability.value("available").toBool()) availability.insert("reason", "The recording backend is unavailable.");
        return availability;
    };
    registerAction("recording.start", objectSchema(), [this](const QString& id, const QJsonObject&) {
        auto* recorder = UBPodcastController::instance();
        if (!recorder) { fail(id, "UNAVAILABLE", "The recording backend is unavailable."); return; }
        if (recorder->recordingState() != UBPodcastController::Stopped) { fail(id, "BUSY", "A recording is already running."); return; }
        mApiRecordingStart = true;
        if (!recorder->startLocalRecording()) { mApiRecordingStart = false; fail(id, "UNAVAILABLE", "The recording backend could not start."); return; }
        mApiRecordingStart = false;
        mRecordingFile = recorder->recordingFile();
        const QString file = mRecordingFile;
        mScope->onCleanup([recorder = QPointer<UBPodcastController>(recorder), file] {
            if (recorder && recorder->recordingFile() == file) recorder->stop();
        });
        finish(id, QJsonObject{{"state", "recording"}, {"url", QUrl::fromLocalFile(file).toString()}});
    },
        objectSchema({{"state", string()}, {"url", string()}}, {"state", "url"}),
        recordingAvailability);
    const auto ownedRecordingAvailability = [this] {
        QJsonObject availability{{"supported", true}, {"available", !mRecordingFile.isEmpty()}};
        if (mRecordingFile.isEmpty()) availability.insert("reason", "No recording is owned by this connection.");
        return availability;
    };
    registerAction("recording.stop", objectSchema(), [this](const QString& id, const QJsonObject&) {
        auto* recorder = UBPodcastController::instance();
        if (!recorder) { fail(id, "UNAVAILABLE", "The recording backend is unavailable."); return; }
        if (mRecordingFile.isEmpty() || recorder->recordingFile() != mRecordingFile || recorder->recordingState() == UBPodcastController::Stopped) {
            fail(id, "UNAVAILABLE", "This connection owns no active recording."); return;
        }
        if (recorder->recordingState() == UBPodcastController::Stopping) { fail(id, "BUSY", "The recording is already stopping."); return; }
        auto* operation = new QTimer(this);
        auto done = std::make_shared<bool>(false);
        const QString ownedFile = mRecordingFile;
        const auto complete = [this, id, operation, done, ownedFile](bool ok, const QString& file, bool timedOut) {
            if (*done || isClosed()) return;
            *done = true;
            operation->deleteLater();
            if (timedOut)
            {
                if (mRecordingFile == ownedFile)
                {
                    mRecordingFile.clear();
                }
                mRecordingStopRequest.clear();
                fail(id, "IO_ERROR", "The recording file could not be finalized.");
                return;
            }
            mRecordingStopRequest.clear();
            mRecordingStopFile.clear();
            if (mRecordingFile == ownedFile)
            {
                mRecordingFile.clear();
            }
            if (!ok || file != ownedFile || QFileInfo(file).size() == 0)
            {
                fail(id, "IO_ERROR", "The recording file could not be finalized.");
                return;
            }
            finish(id, QJsonObject{{"state", "stopped"}, {"url", QUrl::fromLocalFile(file).toString()},
                                    {"bytes", static_cast<double>(QFileInfo(file).size())}});
        };
        connect(recorder, &UBPodcastController::recordingFinished, operation,
                [complete](bool ok, const QString& file) { complete(ok, file, false); });
        connect(this, &UBAPIRequestDispatcher::closed, operation, &QObject::deleteLater);
        connect(operation, &QTimer::timeout, operation, [complete] { complete(false, {}, true); });
        operation->setSingleShot(true);
        operation->start(60000);
        mRecordingStopRequest = id;
        mRecordingStopFile = ownedFile;
        recorder->stop();
    },
        objectSchema({{"state", string()}, {"url", string()}, {"bytes", number()}}, {"state", "url", "bytes"}),
        ownedRecordingAvailability);
    for (const QString& action : {QString("recording.pause"), QString("recording.resume")})
    {
        registerAction(action, objectSchema(), [this, action](const QString& id, const QJsonObject&)
        {
            auto* recorder = UBPodcastController::instance();
            if (!recorder)
            {
                fail(id, "UNAVAILABLE", "The recording backend is unavailable.");
                return;
            }
            const auto state = recorder->recordingState();
            if (mRecordingFile.isEmpty() || recorder->recordingFile() != mRecordingFile || state == UBPodcastController::Stopped)
            {
                fail(id, "UNAVAILABLE", "This connection owns no active recording.");
                return;
            }
            if (!recorder->canPause())
            {
                fail(id, "UNSUPPORTED", "The recording encoder cannot pause.");
                return;
            }
            const bool pausing = action == "recording.pause";
            const auto requested = pausing ? UBPodcastController::Paused : UBPodcastController::Recording;
            if (state == UBPodcastController::Stopping)
            {
                fail(id, "BUSY", "The recording is stopping.");
                return;
            }
            if (state != requested)
            {
                if (pausing)
                {
                    recorder->pause();
                }
                else
                {
                    recorder->unpause();
                }
            }
            if (recorder->recordingState() != requested)
            {
                fail(id, "IO_ERROR", "The recording encoder could not change state.");
                return;
            }
            finish(id, QJsonObject{{"state", pausing ? "paused" : "recording"}, {"url", QUrl::fromLocalFile(mRecordingFile).toString()}});
        },
            objectSchema({{"state", string()}, {"url", string()}}, {"state", "url"}),
            ownedRecordingAvailability);
    }

    const QString cameraFolder = UBSettings::settings()->applicationApplicationsLibraryDirectory() + "/Camera.wgt";
    registerAction("webcam.open", objectSchema({{"documentId", string()}, {"pageId", string()}, {"geometry", frameSchema()}},
        {"documentId", "pageId", "geometry"}), [this, cameraFolder](const QString& id, const QJsonObject& args) {
        const QString folder = cameraFolder;
        if (!QFileInfo::exists(folder + "/config.xml")) { fail(id, "UNAVAILABLE", "The native Camera application is not installed."); return; }
        auto parameters = args;
        parameters.insert("source", QJsonObject{{"url", QUrl::fromLocalFile(folder).toString()}});
        addResource(id, parameters, true);
    },
        objectResult,
        [cameraFolder] {
            QJsonObject availability{{"supported", true}, {"available", QFileInfo::exists(cameraFolder + "/config.xml")}};
            if (!availability.value("available").toBool()) availability.insert("reason", "The native Camera application is not installed.");
            return availability;
        });
    registerAction("webcam.close", objectTarget, [this](const QString& id, const QJsonObject& args) {
        const auto scene = requireScene(id, args.value("documentId").toString(), args.value("pageId").toString(), true);
        if (!scene) return;
        const QUuid objectId(args.value("objectId").toString());
        const auto camera = mCameras.value(objectId);
        if (!camera || camera->scene() != scene) { fail(id, "NOT_FOUND", "This connection does not own that camera."); return; }
        camera->evaluateScript(stopCamera, [guard = QPointer<UBOpenBoardAPI>(this), camera, id, objectId](const QVariant& stopped) {
            if (!guard || guard->isClosed()) return;
            if (!camera || !stopped.toBool()) { guard->fail(id, "UNAVAILABLE", "The camera could not be stopped."); return; }
            camera->freeze();
            guard->mCameras.remove(objectId);
            guard->finish(id, QJsonObject{{"objectId", objectId.toString(QUuid::WithoutBraces)}, {"state", "stopped"}});
        });
    },
        objectSchema({{"objectId", string()}, {"state", string()}}, {"objectId", "state"}),
        [this] {
            QJsonObject availability{{"supported", true}, {"available", !mCameras.isEmpty()}};
            if (mCameras.isEmpty()) availability.insert("reason", "This connection owns no camera.");
            return availability;
        });
    mScope->onCleanup([guard = QPointer<UBOpenBoardAPI>(this)] {
        if (!guard) return;
        for (const auto& camera : guard->mCameras) if (camera) camera->runScript(stopCamera);
        guard->mCameras.clear();
    });
}
