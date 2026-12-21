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
#include "api/core/UBAPIObjectObserver.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonArray>
#include <QLocale>
#include <QPointer>
#include <QUndoStack>
#include <utility>

#include "board/UBBoardController.h"
#include "board/UBBoardPaletteManager.h"
#include "board/UBDrawingController.h"
#include "board/UBFeaturesController.h"
#include "core/UBApplication.h"
#include "core/UBApplicationController.h"
#include "core/UBDocumentManager.h"
#include "core/UBPersistenceManager.h"
#include "core/UBSettings.h"
#include "core/UBThemeManager.h"
#include "document/UBDocumentController.h"
#include "document/UBDocumentProxy.h"
#include "document/UBDocument.h"
#include "document/UBDocumentToc.h"
#include "domain/UBGraphicsScene.h"
#include "podcast/UBPodcastController.h"

namespace
{
    const QStringList toolNames{"pen", "eraser", "marker", "selector", "interact", "hand",
                                "zoomIn", "zoomOut", "pointer", "line", "text", "capture"};

    QJsonArray importFormats()
    {
        if (auto* manager = UBDocumentManager::documentManager())
            return QJsonArray::fromStringList(manager->importFileExtensions(true));
        return QJsonArray{};
    }

    QString recordingState()
    {
        const auto* recorder = UBPodcastController::instance();
        switch (recorder ? recorder->recordingState() : UBPodcastController::Stopped)
        {
            case UBPodcastController::Recording:
                return "recording";
            case UBPodcastController::Paused:
                return "paused";
            case UBPodcastController::Stopping:
                return "stopping";
            case UBPodcastController::Stopped:
                break;
        }
        return "idle";
    }
}

UBOpenBoardAPI::UBOpenBoardAPI(std::shared_ptr<UBAPIWorkScope> scope, QObject* parent, UBAPIHostProfile profile)
    : UBAPIRequestDispatcher(parent, profile)
    , mScope(std::move(scope))
{
    Q_ASSERT(mScope);
    connect(this, &UBAPIRequestDispatcher::closed, this, [scope = mScope] { scope->invalidate(); });
    registerCommand("getCapabilities", objectSchema(), [this](const QString& id, const QJsonObject&)
    {
        finish(id, capabilities());
    });
    registerCommand("getState", objectSchema(), [this](const QString& id, const QJsonObject&)
    {
        const auto document = UBApplication::boardController->activeDocument();
        if (document && document->isPageMutationInProgress())
        {
            fail(id, "BUSY", "The document page structure is being changed.");
            return;
        }
        const auto scene = UBApplication::boardController->activeScene();
        if (scene && scene->isContentChangeInProgress())
        {
            fail(id, "BUSY", "A native content interaction is still in progress.");
            return;
        }
        QPointer<UBOpenBoardAPI> guard(this);
        if (scene)
            scene->flushContentChanges();
        if (!guard || isClosed())
            return;
        finish(id, state());
    }, UBAPIProfiles::Board);
    registerCommand("getSettings", objectSchema(), [this](const QString& id, const QJsonObject&)
    {
        finish(id, settings());
    }, UBAPIProfiles::All);
    registerCommand("setTool", objectSchema({{"tool", QJsonObject{
                        {"type", "string"}, {"enum", QJsonArray::fromStringList(toolNames)}}}}, {"tool"}),
                    [this](const QString& id, const QJsonObject& parameters)
    {
        const auto scene = UBApplication::boardController->activeScene();
        if (!scene)
        {
            fail(id, "UNAVAILABLE", "There is no active board scene.");
            return;
        }
        if (!scene->document() || !mScope->containsPage(scene->document()->uuid(), scene->uuid()))
        {
            fail(id, "CONTEXT_CHANGED", "The active page is outside the native work scope.");
            return;
        }
        const int tool = toolNames.indexOf(parameters.value("tool").toString());
        auto* drawing = UBDrawingController::drawingController();
        QPointer<UBOpenBoardAPI> guard(this);
        drawing->setStylusTool(tool, UBNativeChange::api(id));
        if (guard)
            finish(id, QJsonObject{{"tool", toolName(drawing->stylusTool())}});
    }, UBAPIProfiles::Board);

    registerPageCommands();
    registerObjectCommands();
    registerResourceCommands();
    registerUICommands();
    registerWidgetCommands();
    registerActionCommands();

    // All profiles observe settings changes (language/theme/toolbarPosition).
    connect(UBSettings::settings()->appToolBarPositionedAtTop, &UBSetting::changed, this, [this]
    {
        publish("settingsChanged", settings(), UBNativeChangeScope::current());
    });
    if (auto* themeManager = UBThemeManager::instance())
    {
        connect(themeManager, &UBThemeManager::themeChanged, this, [this](bool)
        {
            publish("settingsChanged", settings(), UBNativeChange::system());
        });
    }

    // Minimal profiles (StartupHints, LibrarySearch) never observe board/scene/recording activity.
    if (UBAPIProfiles::Board.testFlag(hostProfile()))
    {
        if (UBApplication::boardController)
        {
            observeScene(UBApplication::boardController->activeScene());
            connect(UBApplication::boardController, &UBBoardController::activeSceneChangedDetailed, this,
                    [this](const UBNativeChange& change)
            {
                observeScene(UBApplication::boardController->activeScene());
                publishContextChanged(change);
            });
        }

        if (auto* persistence = UBPersistenceManager::persistenceManager())
        {
            connect(persistence, &UBPersistenceManager::documentPagesChanged, this,
                    [this](UBDocument* document, const QString& operation, const QStringList& affectedPageIds,
                           const UBNativeChange& change)
            {
                if (!document || !document->proxy() || !mScope->document(document->proxy()->uuid()))
                {
                    return;
                }
                QJsonArray pages;
                for (int index = 0; index < document->pageCount(); ++index)
                    pages.append(document->toc()->uuid(index).toString(QUuid::WithoutBraces));
                QJsonArray affected;
                for (const QString& pageId : affectedPageIds)
                    affected.append(pageId);
                const auto scene = UBApplication::boardController ? UBApplication::boardController->activeScene() : nullptr;
                const bool activeBelongsToDocument = scene && scene->document() &&
                                                     scene->document()->uuid() == document->proxy()->uuid();
                publish("pagesChanged", {{"operation", operation},
                                          {"affectedPageIds", affected},
                                          {"documentRevision", document->toc()->revision().toString(QUuid::WithoutBraces)},
                                          {"pageIds", pages},
                                          {"activePageId", activeBelongsToDocument
                                               ? QJsonValue(scene->uuid().toString(QUuid::WithoutBraces))
                                               : QJsonValue(QJsonValue::Null)}}, change,
                        {{"documentId", document->proxy()->uuid().toString(QUuid::WithoutBraces)},
                         {"pageId", QJsonValue::Null}, {"pageIndex", QJsonValue::Null}});
            });
        }

        if (auto* drawing = UBDrawingController::drawingController())
        {
            connect(drawing, &UBDrawingController::stylusToolChangedDetailed, this,
                    [this](int tool, int previous, const UBNativeChange& change)
            {
                publish("toolChanged", {{"tool", toolName(tool)}, {"previousTool", toolName(previous)}}, change);
            });
            connect(drawing, &UBDrawingController::stylusToolActivated, this,
                    [this](int tool, const UBNativeChange& change)
            {
                publish("toolActivated", {{"tool", toolName(tool)}}, change);
            });
        }

        if (UBApplication::applicationController)
        {
            connect(UBApplication::applicationController, &UBApplicationController::mainModeChanged, this, [this]
            {
                publishContextChanged(UBNativeChangeScope::current());
            });
            connect(UBApplication::applicationController, &UBApplicationController::desktopMode, this, [this]
            {
                publishContextChanged(UBNativeChangeScope::current());
            });
        }

        if (UBApplication::undoStack)
        {
            connect(UBApplication::undoStack, &QUndoStack::indexChanged, this, [this]
            {
                const auto scene = UBApplication::boardController ? UBApplication::boardController->activeScene() : nullptr;
                publish("historyChanged", state().value("history").toObject(), scene ? scene->contentChange() : UBNativeChange{});
            });
        }

        if (UBAPIProfiles::Internal.testFlag(hostProfile()))
        {
            if (auto* recorder = UBPodcastController::instance())
            {
                auto previous = std::make_shared<UBPodcastController::RecordingState>(recorder->recordingState());
                connect(recorder, &UBPodcastController::recordingStateChanged, this, [this, previous](UBPodcastController::RecordingState state)
                {
                    const auto from = std::exchange(*previous, state);
                    if (mApiRecordingStart)
                    {
                        mApiRecordingStart = false;
                        return;
                    }
                    // Resuming a paused recording does not start a new one.
                    if (state != UBPodcastController::Recording || from == UBPodcastController::Paused)
                    {
                        return;
                    }
                    auto* current = UBPodcastController::instance();
                    const QString file = current ? current->recordingFile() : QString();
                    publishOperation("recording.start", UBNativeOutcome::Succeeded,
                                     {{"state", "recording"},
                                      {"url", file.isEmpty() ? QJsonValue() : QJsonValue(QUrl::fromLocalFile(file).toString())}},
                                     UBNativeChange::user());
                });
                connect(recorder, &UBPodcastController::recordingFinished, this, [this](bool ok, const QString& file)
                {
                    handleRecordingFinished(ok, file);
                });
            }

            if (auto* documents = UBApplication::documentController)
            {
                connect(documents, &UBDocumentController::exportFinished, this, [this](UBNativeOutcome outcome, const QString& file)
                {
                    QJsonObject result;
                    if (outcome == UBNativeOutcome::Succeeded)
                    {
                        result = {{"url", QUrl::fromLocalFile(file).toString()},
                                  {"bytes", static_cast<double>(QFileInfo(file).size())}};
                    }
                    publishOperation("document.export", outcome, result, UBNativeChange::user());
                });
                connect(documents, &UBDocumentController::importFinished, this, [this](UBNativeOutcome outcome)
                {
                    publishOperation("document.import", outcome, {}, UBNativeChange::user());
                });
                connect(documents, &UBDocumentController::folderCreationFinished, this, [this](UBNativeOutcome outcome)
                {
                    publishOperation("folder.create", outcome, {}, UBNativeChange::user());
                });
            }

            if (auto* palettes = UBApplication::boardController ? UBApplication::boardController->paletteManager() : nullptr)
            {
                connect(palettes, &UBBoardPaletteManager::captureFinished, this, [this](UBNativeOutcome outcome)
                {
                    publishOperation("capture.start", outcome, {}, UBNativeChange::user());
                });
            }
        }
    }

    mPreviousContext = context();
    mPreviousContext.insert("mode", modeName());
}

void UBOpenBoardAPI::authorizeDestination(const QString& directory)
{
    mScope->authorizeDestination(directory);
}

void UBOpenBoardAPI::handleRecordingFinished(bool ok, const QString& file)
{
    if (mRecordingFile == file)
    {
        mRecordingFile.clear();
    }
    if (!mRecordingStopFile.isEmpty() && mRecordingStopFile == file)
    {
        mRecordingStopRequest.clear();
        mRecordingStopFile.clear();
        return;
    }
    QJsonObject result{{"state", ok ? "stopped" : "failed"}, {"url", QUrl::fromLocalFile(file).toString()}};
    if (ok)
    {
        result.insert("bytes", static_cast<double>(QFileInfo(file).size()));
    }
    publishOperation("recording.stop", ok ? UBNativeOutcome::Succeeded : UBNativeOutcome::Failed, result,
                     UBNativeChange::user());
}

UBOpenBoardAPI::~UBOpenBoardAPI()
{
    close();
    mScope->invalidate();
}

QJsonObject UBOpenBoardAPI::capabilities() const
{
    QJsonArray events{"settingsChanged"};
    if (UBAPIProfiles::Board.testFlag(hostProfile()))
    {
        events = QJsonArray{"contextChanged", "pagesChanged", "toolChanged", "toolActivated", "historyChanged",
                            "settingsChanged", "objectCreated", "objectChanged", "objectRemoved", "selectionChanged",
                            "strokeCommitted", "eraseCommitted", "toolSettingsChanged", "viewChanged",
                            "backgroundChanged", "panelChanged", "operationFinished", "mediaStateChanged"};
    }
    if (UBAPIProfiles::WidgetCapable.testFlag(hostProfile()))
    {
        events.append("widgetEntered");
        events.append("widgetLeft");
        events.append("widgetRemoving");
        events.append("widgetDropped");
    }

    return {{"apiVersion", "2.0.0"}, {"openboardVersion", QCoreApplication::applicationVersion()},
            {"hostProfile", UBAPIProfiles::name(hostProfile())},
            {"methods", QJsonArray::fromStringList(commandNames())}, {"commandSchemas", commandSchemas()},
            {"events", events},
            {"objectTypes", QJsonArray::fromStringList(UBAPIObjectObserver::objectTypes())},
            {"objectDescriptors", UBAPIObjectObserver::descriptors(canUnlock())},
            {"tools", QJsonArray::fromStringList(toolNames)},
            {"toolSettings", toolCapabilities()},
            {"backgrounds", backgroundCatalog()},
            {"actions", actionCapabilities()},
            {"modes", QJsonArray{"board", "documents", "desktop", "web"}},
            {"panels", QJsonArray{"left", "right"}},
            {"panelTabs", panelTabs()},
            {"persistence", QJsonArray{"session", "user"}},
            {"resourceCategories", QJsonArray{UBFeaturesController::picturesPath, UBFeaturesController::audiosPath,
                                              UBFeaturesController::moviesPath, UBFeaturesController::appPath}},
            {"exportFormats", QJsonArray{"pdf", "openboard", "png"}},
            {"importFormats", importFormats()},
            {"stateFields", QJsonArray{"sequence", "documentId", "pageId", "pageIndex", "documentRevision", "pageCount", "pageSize", "selection", "mode", "tool", "toolSettings", "history", "recording", "settings", "view", "background", "panels", "folders"}},
            {"pages", QJsonObject{{"indexBase", 0}, {"revisionType", "opaqueString"}, {"thumbnailFormat", "data:image/png;base64"}}},
            {"settings", QJsonObject{
                {"toolbarPosition", QJsonObject{{"values", QJsonArray{"top", "bottom"}}, {"writable", true}, {"persistence", QJsonArray{"session", "user"}}}},
                {"language", QJsonObject{{"type", "string"}, {"writable", false}}},
                {"theme", QJsonObject{{"values", QJsonArray{"light", "dark"}}, {"writable", false}}}}},
            {"units", QJsonObject{{"coordinates", "scene"}, {"thickness", "scene"}, {"opacity", QJsonArray{0, 1}}}},
            {"transport", QJsonObject{{"maximumPendingRequests", MaximumPendingRequests}, {"retainedResults", RetainedResults}}}};
}

QString UBOpenBoardAPI::toolName(int tool)
{
    return tool >= 0 && tool < toolNames.size() ? toolNames.at(tool) : QString();
}

QString UBOpenBoardAPI::modeName()
{
    auto* controller = UBApplication::applicationController;
    if (!controller)
        return {};
    if (controller->isShowingDesktop())
        return "desktop";
    switch (controller->displayMode())
    {
        case UBApplicationController::Board: return "board";
        case UBApplicationController::Document: return "documents";
        case UBApplicationController::Internet:
        case UBApplicationController::WebDocument: return "web";
    }
    return {};
}

QJsonObject UBOpenBoardAPI::context() const
{
    if (!UBApplication::boardController)
        return {{"documentId", QJsonValue::Null}, {"pageId", QJsonValue::Null}, {"pageIndex", QJsonValue::Null}};
    const auto scene = UBApplication::boardController->activeScene();
    if (!scene || !scene->document())
        return {{"documentId", QJsonValue::Null}, {"pageId", QJsonValue::Null}, {"pageIndex", QJsonValue::Null}};
    return {{"documentId", scene->document()->uuid().toString(QUuid::WithoutBraces)},
            {"pageId", scene->uuid().toString(QUuid::WithoutBraces)},
            {"pageIndex", UBApplication::boardController->activeSceneIndex()}};
}

QJsonObject UBOpenBoardAPI::settings() const
{
    QString language = QLocale().name();
    if (language.length() > 2 && language.at(2) == QLatin1Char('_'))
    {
        language[2] = QLatin1Char('-');
    }
    const auto* themeManager = UBThemeManager::instance();
    return {
        {"toolbarPosition", UBSettings::settings()->appToolBarPositionedAtTop->get().toBool() ? "top" : "bottom"},
        {"language", language},
        {"theme", (themeManager && themeManager->isDarkMode()) ? "dark" : "light"}
    };
}

QJsonObject UBOpenBoardAPI::state() const
{
    QJsonObject snapshot = context();
    const auto* history = UBApplication::undoStack.data();
    auto* preferences = UBSettings::settings();
    const auto scene = UBApplication::boardController->activeScene();
    const bool dark = scene && scene->isDarkBackground();
    const auto document = scene && scene->document() ? UBDocument::getDocument(scene->document()) : nullptr;
    snapshot.insert("documentRevision", document && document->isPageStructureReady()
                    ? QJsonValue(document->toc()->revision().toString(QUuid::WithoutBraces)) : QJsonValue(QJsonValue::Null));
    snapshot.insert("pageCount", document && document->isPageStructureReady()
                    ? QJsonValue(document->pageCount()) : QJsonValue(QJsonValue::Null));
    const QSize pageSize = scene ? scene->nominalSize() : QSize();
    snapshot.insert("pageSize", pageSize.isValid()
                    ? QJsonValue(QJsonObject{{"width", pageSize.width()}, {"height", pageSize.height()}})
                    : QJsonValue(QJsonValue::Null));
    // The selection is page content: only reported for a page inside the work scope of this host.
    const bool inScope = scene && scene->document() && mScope->containsPage(scene->document()->uuid(), scene->uuid());
    const auto* observer = inScope ? mObjectObservers.value(scene.get()) : nullptr;
    snapshot.insert("selection", observer && observer->snapshot().error.isEmpty()
                    ? QJsonValue(observer->selection()) : QJsonValue(QJsonValue::Null));
    snapshot.insert("sequence", static_cast<double>(mSequence));
    snapshot.insert("mode", modeName());
    snapshot.insert("tool", toolName(UBDrawingController::drawingController()->stylusTool()));
    snapshot.insert("toolSettings", QJsonObject{
        {"pen", QJsonObject{
            {"color", UBAPIValue::color(preferences->penColor(dark))},
            {"colors", QJsonObject{{"onLight", UBAPIValue::color(preferences->penColor(false))},
                                   {"onDark", UBAPIValue::color(preferences->penColor(true))}}},
            {"width", preferences->currentPenWidth()},
            {"presetIndex", preferences->hasCustomPenWidth() ? QJsonValue(QJsonValue::Null)
                                                             : QJsonValue(preferences->penWidthIndex())}}},
        {"marker", QJsonObject{
            {"color", UBAPIValue::color(preferences->markerColor(dark))},
            {"colors", QJsonObject{{"onLight", UBAPIValue::color(preferences->markerColor(false))},
                                   {"onDark", UBAPIValue::color(preferences->markerColor(true))}}},
            {"width", preferences->currentMarkerWidth()},
            {"presetIndex", preferences->hasCustomMarkerWidth() ? QJsonValue(QJsonValue::Null)
                                                                : QJsonValue(preferences->markerWidthIndex())},
            {"opacity", preferences->markerAlpha()}}},
        {"eraser", QJsonObject{
            {"width", preferences->currentEraserWidth()},
            {"presetIndex", preferences->hasCustomEraserWidth() ? QJsonValue(QJsonValue::Null)
                                                                : QJsonValue(preferences->eraserWidthIndex())}}}});
    snapshot.insert("history", QJsonObject{{"canUndo", history && history->canUndo()},
                                           {"canRedo", history && history->canRedo()},
                                           {"index", history ? history->index() : 0}});
    snapshot.insert("recording", recordingState());
    snapshot.insert("settings", settings());
    snapshot.insert("view", viewState());
    snapshot.insert("background", backgroundState());
    snapshot.insert("panels", panelState());
    snapshot.insert("folders", workFolders());
    return snapshot;
}

void UBOpenBoardAPI::publish(const QString& type, const QJsonObject& data, const UBNativeChange& change,
                             const QJsonObject& target)
{
    if (isClosed())
        return;
    QJsonObject event = target.isEmpty() ? context() : target;
    const char* origin = change.origin == UBNativeChange::Origin::User ? "user"
                       : change.origin == UBNativeChange::Origin::API ? "api" : "system";
    const char* cause = "direct";
    switch (change.cause)
    {
        case UBNativeChange::Cause::Direct: break;
        case UBNativeChange::Cause::Undo: cause = "undo"; break;
        case UBNativeChange::Cause::Redo: cause = "redo"; break;
        case UBNativeChange::Cause::Load: cause = "load"; break;
        case UBNativeChange::Cause::Reset: cause = "reset"; break;
    }
    event.insert("sequence", static_cast<double>(++mSequence));
    event.insert("type", type);
    event.insert("sessionId", QJsonValue::Null);
    event.insert("attemptId", QJsonValue::Null);
    event.insert("origin", origin);
    event.insert("cause", cause);
    event.insert("requestId", change.requestId.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(change.requestId));
    event.insert("data", data);
    emit eventPublished(event);
}

void UBOpenBoardAPI::publishContextChanged(const UBNativeChange& change)
{
    QJsonObject current = context();
    current.insert("mode", modeName());
    publish("contextChanged", {{"mode", modeName()},
                               {"previous", mPreviousContext.isEmpty() ? QJsonValue(QJsonValue::Null)
                                                                       : QJsonValue(mPreviousContext)}}, change);
    mPreviousContext = current;
}

void UBOpenBoardAPI::publishOperation(const QString& action, UBNativeOutcome outcome, const QJsonObject& result,
                                      const UBNativeChange& change, const QJsonObject& target)
{
    QString status = "failed";
    if (outcome == UBNativeOutcome::Succeeded)
    {
        status = "succeeded";
    }
    else if (outcome == UBNativeOutcome::Cancelled)
    {
        status = "cancelled";
    }
    publish("operationFinished", {{"action", action}, {"status", status}, {"result", result}}, change, target);
}
