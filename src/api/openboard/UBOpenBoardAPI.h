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

#pragma once

#include "api/core/UBAPIRequestDispatcher.h"
#include "api/core/UBAPIWidgetHost.h"
#include "core/UBNativeChange.h"

#include <QHash>
#include <QList>
#include <QUuid>

#include <memory>
#include <optional>

class QGraphicsSceneDragDropEvent;
class QMimeData;
class QUndoCommand;
class UBAPIWorkScope;
class UBBackgroundRuling;
class UBDocument;
class UBGraphicsScene;
class UBAPIObjectObserver;
class QGraphicsItem;
class UBFeaturesController;
class UBGraphicsWidgetItem;
struct sDownloadFileDesc;

/**
 * Native OpenBoard API exposed to a single trusted JavaScript page through QWebChannel.
 *
 * The API owns no document by itself: every document, folder, page and export
 * destination it can touch belongs to the UBAPIWorkScope granted by the native
 * host. Closing the dispatcher invalidates the scope, which revokes every pending
 * guard and runs the registered cleanup callbacks (temporary settings, session
 * library resources, owned cameras).
 *
 * Commands are registered in groups implemented by the sibling UBOpenBoard*API.cpp
 * files. Events are published through eventPublished() with monotonic sequence
 * numbers, an origin (user, api, system) and a history cause (direct, undo, redo,
 * load, reset).
 */
class UBOpenBoardAPI final : public UBAPIRequestDispatcher
{
    Q_OBJECT

public:
    explicit UBOpenBoardAPI(std::shared_ptr<UBAPIWorkScope> scope, QObject* parent = nullptr,
                            UBAPIHostProfile profile = UBAPIHostProfile::Tutorial);
    ~UBOpenBoardAPI() override;

    // Native owners only: allow explicit export destinations for programmatic callers.
    // File dialogs selected by the user are natively approved without this call.
    void authorizeDestination(const QString& directory);

    /**
     * @brief Bind the native widget host (item, active web view, placement) to this bridge.
     */
    void setWidgetHost(UBAPIWidgetHost host);

    /**
     * @brief Return the current widget context snapshot for preload or inspection.
     */
    QJsonObject widgetContext() const;

    /**
     * @brief Return the current widget preference map for preload or inspection.
     */
    QJsonObject widgetData() const;

    /**
     * @brief Return the current exposed settings snapshot (including language and theme).
     */
    QJsonObject settings() const;

    /**
     * @brief Build the synchronous preload snapshot injected for sankore-compat.js.
     */
    QJsonObject buildLegacyPreload() const;

    /**
     * @brief Process a file/HTML drop onto a widget when processFileDrop is enabled.
     */
    bool processWidgetDropEvent(QGraphicsSceneDragDropEvent* event);

    /**
     * @brief Return true if the dropped mime data carries a supported image, audio, or video.
     */
    bool isDropableWidgetData(const QMimeData* mimeData) const;

    /**
     * @brief Publish widget lifecycle events scoped exclusively to this bridge instance.
     */
    void notifyWidgetEntered();
    void notifyWidgetLeft();
    void notifyWidgetRemoving();

signals:
    void eventPublished(const QJsonObject& event);

private:
    friend class UBAPITestBridge;

    void handleRecordingFinished(bool ok, const QString& file);
    // Capability and state reads.
    QJsonObject capabilities() const;
    QJsonObject state() const;
    QJsonObject context() const;
    QJsonObject viewState() const;
    QJsonObject panelState() const;
    QJsonObject panelTabs() const;
    QJsonObject backgroundState() const;
    QJsonArray backgroundCatalog() const;
    // Background properties shared by setBackground and insertPage; only supplied ones change.
    struct BackgroundRequest
    {
        std::optional<bool> dark;
        std::optional<const UBBackgroundRuling*> ruling;
        std::optional<int> gridSize;
    };
    QJsonObject backgroundProperties() const;
    std::optional<BackgroundRequest> backgroundRequest(const QString& requestId, const QJsonObject& args);
    QJsonObject toolCapabilities() const;
    QJsonObject actionCapabilities() const;
    QJsonArray workFolders() const;
    // Command groups, one registration function per sibling implementation file.
    void registerPageCommands();
    void registerObjectCommands();
    void registerObjectEdits();
    void registerStrokeCommands();
    bool editStroke(const QString& command, const QString& requestId, const QJsonObject& parameters,
                    const std::shared_ptr<UBGraphicsScene>& scene);
    bool prepareStrokeUpdate(const std::shared_ptr<UBGraphicsScene>& scene, const QUuid& uuid,
                             const QJsonObject& changes,
                             std::function<void(const std::function<void(QUndoCommand*)>&)>& apply,
                             QString& errorCode, QString& errorMessage);
    bool prepareStrokeRemoval(const std::shared_ptr<UBGraphicsScene>& scene, const QUuid& uuid,
                              QList<QGraphicsItem*>& polygons, QString& errorCode, QString& errorMessage);
    void removeStrokePolygons(const std::shared_ptr<UBGraphicsScene>& scene,
                              const QList<QGraphicsItem*>& polygons);
    void registerResourceCommands();
    void registerUICommands();
    void registerActionCommands();
    void registerWidgetCommands();
    void registerDocumentActions();
    void registerLibraryActions();
    void registerIntegrationActions();
    void registerWidgetActions();
    void onWidgetDownloadFinished(bool success, sDownloadFileDesc desc, QByteArray data);
    void registerAction(const QString& name, QJsonObject schema, Handler handler,
                        QJsonObject result = {}, std::function<QJsonObject()> availability = {},
                        UBAPIHostProfiles allowedProfiles = UBAPIProfiles::Internal);
    // Shared command helpers.
    std::unique_ptr<QGraphicsItem> buildShapeItem(const QJsonObject& parameters,
                                                  QString& errorCode, QString& errorMessage) const;
    std::unique_ptr<QGraphicsItem> buildTextItem(const QJsonObject& parameters,
                                                 QString& errorCode, QString& errorMessage) const;
    std::unique_ptr<QGraphicsItem> buildStrokeItem(const std::shared_ptr<UBGraphicsScene>& scene,
                                                   const QJsonObject& parameters, QString& strokeId,
                                                   QString& errorCode, QString& errorMessage) const;
    void addResource(const QString& requestId, const QJsonObject& parameters, bool camera = false);
    void addObjectBatch(const QString& requestId, const QJsonObject& parameters);
    void insertNativeTool(const QString& requestId, const QJsonObject& parameters, const QUrl& url,
                          const QJsonObject& geometry, bool sized);
    void importLibraryResource(const QString& requestId, const QUrl& source, const QByteArray& bytes,
                               const QString& name, const QString& categoryId, const QString& persistence);
    void selectFile(const QString& requestId, bool save, const QString& filter,
                    const std::function<void(const QString&)>& complete);
    UBFeaturesController* library() const;
    QUrl resourceUrl(const QString& resourceId) const;
    void fetchResource(const QString& requestId, const QUrl& url,
                       const std::function<void(const QUrl&, const QByteArray&)>& complete,
                       QObject* context = nullptr,
                       const std::function<void(const QString&, const QString&)>& onError = {});
    // Identity resolution; each helper reports the request failure before returning empty.
    std::shared_ptr<UBDocument> requireDocument(const QString& requestId, const QString& documentId);
    std::shared_ptr<UBGraphicsScene> requireScene(const QString& requestId, const QString& documentId, const QString& pageId,
                                                bool writable = false);
    // protectedAllowed: also return a locked object or the page background, for a lock change.
    QGraphicsItem* requireObject(const QString& requestId, const std::shared_ptr<UBGraphicsScene>& scene,
                                const QString& objectId, bool protectedAllowed = false);
    // Only internal hosts may unlock objects.
    bool canUnlock() const;
    UBAPIObjectObserver* observeScene(const std::shared_ptr<UBGraphicsScene>& scene);
    void navigateToPage(const QString& requestId, const std::shared_ptr<UBDocument>& document, const QUuid& pageId);
    // Event publication.
    void publish(const QString& type, const QJsonObject& data, const UBNativeChange& change = {},
                 const QJsonObject& target = {});
    void publishContextChanged(const UBNativeChange& change);
    void publishOperation(const QString& action, UBNativeOutcome outcome, const QJsonObject& result,
                          const UBNativeChange& change, const QJsonObject& target = {});
    static QString toolName(int tool);
    static QString modeName();

    quint64 mSequence = 0;              ///< Last published state/event sequence number.
    std::shared_ptr<UBAPIWorkScope> mScope;  ///< Granted native work context; never null.
    QHash<UBGraphicsScene*, UBAPIObjectObserver*> mObjectObservers;
    struct Action
    {
        QJsonObject schema;
        QJsonObject result;
        std::function<QJsonObject()> availability;
        Handler handler;
        UBAPIHostProfiles allowedProfiles = UBAPIProfiles::Internal;
    };
    QMap<QString, Action> mActions;               ///< Actions callable through triggerAction.
    QHash<QString, QJsonObject> mActionRequests;  ///< Request id -> publication target, per running action.
    QHash<QUuid, QPointer<UBGraphicsWidgetItem>> mCameras;  ///< Camera widgets owned by this connection.
    QJsonObject mPreviousContext;                 ///< Last published context, for contextChanged diffs.
    QJsonObject mPreviousToolSettings;            ///< Last published tool settings, for toolSettingsChanged.
    QString mRecordingFile;                       ///< Recording owned by this connection; empty when none.
    QString mRecordingStopRequest;                ///< Pending recording.stop request id.
    QString mRecordingStopFile;                   ///< API-owned completion to suppress after request settlement.
    bool mApiRecordingStart = false;              ///< Suppresses the event of an API-initiated recording start.
    UBAPIWidgetHost mWidgetHost;                  ///< Bound widget item and view (empty for non-widget hosts).
    bool mWidgetProcessFileDrop = false;          ///< Whether dropped files are copied/downloaded into widget objects/.
    QList<int> mWidgetDownloadIds;                ///< Pending UBDownloadManager IDs for dropped remote widget assets.
};
