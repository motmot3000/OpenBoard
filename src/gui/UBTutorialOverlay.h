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
#include <QRegion>
#include <QWidget>

class QWebChannel;
class QTimer;
class QWebEngineView;
class UBOpenBoardAPI;
class UBTutorialAPI;
class UBUiTargetRegistry;

/**
 * @brief Web-based guidance overlay hosted by the native application.
 *
 * The overlay owns an internal WebEngine view that renders the bundled
 * TourGuide.js presentation. It exposes the tutorial transport and the
 * OpenBoard bridge on a dedicated channel and forwards the visible region
 * requested by the presentation to the native window mask so that the
 * remaining application stays usable.
 */
class UBTutorialOverlay final : public QWidget
{
    Q_OBJECT

public:
    explicit UBTutorialOverlay(UBUiTargetRegistry* registry, QWidget* parent = nullptr);
    ~UBTutorialOverlay() override;

    /**
     * @brief Creates the web view, exposes both bridges and loads the guide.
     * @return false when the WebEngine integration is unavailable.
     */
    bool start();
    void stop();

    bool isActive() const;
    QWebEngineView* view() const;

signals:
    void started(bool success, const QString& message);
    void stopped();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    bool applyLayout(const QRegion& region);
    bool hostIsFocused() const;
    void syncVisibility();
    void ensureMapped();
    void closeBridges();

    QPointer<UBUiTargetRegistry> mRegistry;
    QWebEngineView* mView = nullptr;
    QWebChannel* mChannel = nullptr;
    UBTutorialAPI* mTutorialBridge = nullptr;
    UBOpenBoardAPI* mOpenBoardBridge = nullptr;
    QMetaObject::Connection mLoadConnection;
    QPointer<QWidget> mPreviousFocus;
    QRegion mVisibleRegion;
    QTimer* mMapWatchdog = nullptr;
    bool mActive = false;
    bool mRemapPending = false;
    bool mUnmanaged = false;
};
