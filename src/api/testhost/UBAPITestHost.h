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

#include <QPointer>
#include <QJsonObject>
#include <QTimer>
#include <QWidget>
#include <memory>

class QLabel;
class QWebChannel;
class QWebEngineView;
class UBGraphicsScene;
class UBOpenBoardAPI;
class UBSceneContentChange;

/** Minimal fixture bridge; never expose a QWidget's properties or slots to the page. */
class UBAPITestBridge final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool smokeMode READ smokeMode CONSTANT)

public:
    UBAPITestBridge(bool smokeMode, QObject* parent);
    ~UBAPITestBridge() override;
    bool smokeMode() const;

public slots:
    void activatePen();
    bool setPageStorageBlocked(bool blocked);
    QJsonObject pageStorageState() const;
    QString seedPageContent();
    QJsonObject pageContent(const QString& pageId) const;
    bool armPageConfirmation(const QString& outcome);
    QJsonObject checkItemIdentity();
    QJsonObject checkShapes();
    QJsonObject prepareIntegrationFixtures();
    QJsonObject widgetPreferences(const QString& objectId) const;
    QJsonObject checkSessionCleanup(const QString& resourceId, const QString& sourceUrl);
    void startBundledWidgetCheck();
    bool armFileDialogCancellation();
    bool insertNativeResource(const QString& resourceId);
    bool runNativeOperation(const QString& operation);
    bool runContentInteraction(const QString& action);
    bool runShapeInteraction(const QString& objectId, const QString& action);
    bool runObjectInteraction(const QStringList& objectIds, const QString& action);
    void setApi(UBOpenBoardAPI* api);
    void report(bool success, const QString& message);

signals:
    void reported(bool success, const QString& message);
    void bundledWidgetCheckFinished(const QJsonObject& result);

private:
    const bool mSmokeMode;
    QString mBlockedDocumentPath;
    QPointer<QTimer> mConfirmationTimer;
    QPointer<UBGraphicsScene> mGestureScene;
    std::unique_ptr<UBSceneContentChange> mShapeGesture;
    QPointer<UBOpenBoardAPI> mApi;
};

/** Development-only host using real controllers inside an isolated application. */
class UBAPITestHost final : public QWidget
{
    Q_OBJECT

public:
    explicit UBAPITestHost(bool smokeMode);
    ~UBAPITestHost() override;

signals:
    void finished(int exitCode);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void resetBridge();
    void report(bool success, const QString& message);
    void complete(bool success, const QString& message);

    const bool mSmokeMode;
    QWebEngineView* mView = nullptr;
    QLabel* mStatus = nullptr;
    QPointer<QWebChannel> mChannel;
    QPointer<UBOpenBoardAPI> mBridge;
    QTimer mTimeout;
    QString mPreviousConnection;
    int mSuccessfulPasses = 0;
    bool mFinished = false;
};
