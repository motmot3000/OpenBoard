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

#include "gui/UBTutorialOverlay.h"

#include "api/core/UBAPIWorkScope.h"
#include "api/openboard/UBOpenBoardAPI.h"
#include "api/tutorial/UBTutorialAPI.h"
#include "board/UBBoardController.h"
#include "core/UBApplication.h"
#include "core/UBPersistenceManager.h"
#include "document/UBDocumentController.h"
#include "gui/UBUiTargetRegistry.h"
#include "web/UBWebController.h"

#include <QApplication>
#include <QResizeEvent>
#include <QTimer>
#include <QUrl>
#include <QWindow>
#include <QWebChannel>
#include <QWebEnginePage>
#include <QWebEngineScriptCollection>
#include <QWebEngineView>

UBTutorialOverlay::UBTutorialOverlay(UBUiTargetRegistry* registry, QWidget* parent)
    : QWidget(parent)
    , mRegistry(registry)
{
    Q_ASSERT(registry);

    setObjectName("tutorialOverlay");
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_NoSystemBackground);

    // On X11 a managed utility window is kept inside the work area (above the
    // panels), and when it is as large as the work area the window manager
    // pseudo-maximises it, then restores it to two thirds of the screen. The
    // veil then no longer matched a fullscreen or maximised OpenBoard window
    // (too high, cut at the bottom) and the geometry kept fighting with the
    // surface, which made every transition stutter. Unmanaged, the overlay keeps
    // exactly the surface geometry; it follows the application state itself
    // since the window manager no longer hides it with OpenBoard.
    mUnmanaged = QGuiApplication::platformName() == QLatin1String("xcb");
    Qt::WindowFlags flags = Qt::Tool | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint;
    if (mUnmanaged)
    {
        flags |= Qt::BypassWindowManagerHint | Qt::WindowDoesNotAcceptFocus;
        setAttribute(Qt::WA_ShowWithoutActivating);
    }
    setWindowFlags(flags);
    setFocusPolicy(Qt::NoFocus);
    hide();

    connect(mRegistry, &UBUiTargetRegistry::surfaceChanged, this, [this] {
        if (!mActive)
            return;
        QWidget* surface = mRegistry->surfaceWidget();
        if (!surface)
            return;
        const QRect rect(surface->mapToGlobal(QPoint(0, 0)), surface->size());
        if (rect != geometry())
            setGeometry(rect);
        if (mUnmanaged)
            syncVisibility();
    });

    // Window managers may hide utility windows while the application is not
    // active. Restore the overlay as soon as OpenBoard is focused again instead
    // of waiting for the next presentation update. Unmanaged, the overlay would
    // stay above every other application and dialog: it is hidden as soon as
    // OpenBoard or its main window loses the activation.
    connect(qApp, &QApplication::applicationStateChanged, this, &UBTutorialOverlay::syncVisibility, Qt::QueuedConnection);
    if (mUnmanaged)
        connect(qApp, &QGuiApplication::focusWindowChanged, this, &UBTutorialOverlay::syncVisibility, Qt::QueuedConnection);

    // Some window managers unmap the utility window without any Qt event
    // (for instance while OpenBoard briefly loses the activation). When the
    // page has nothing new to lay out, nothing would bring the overlay back
    // and clicks meant for the guide would reach the board. A cheap watchdog
    // restores it while the guide is active.
    mMapWatchdog = new QTimer(this);
    mMapWatchdog->setInterval(400);
    connect(mMapWatchdog, &QTimer::timeout, this, &UBTutorialOverlay::syncVisibility);
}

UBTutorialOverlay::~UBTutorialOverlay()
{
    closeBridges();
}

bool UBTutorialOverlay::start()
{
    if (mActive || mChannel)
        return true;
    if (!mRegistry || !mRegistry->surfaceWidget()) {
        emit started(false, tr("The tutorial surface is unavailable."));
        return false;
    }
    if (!mRegistry->surfaceWidget()->isVisible()) {
        emit started(false, tr("The tutorial surface is not visible."));
        return false;
    }

    mPreviousFocus = QApplication::focusWidget();
    if (!mView) {
        mView = new QWebEngineView(this);
        mView->setContextMenuPolicy(Qt::NoContextMenu);
        mView->resize(size());
        mView->page()->setBackgroundColor(Qt::transparent);
    }
    if (mLoadConnection)
        disconnect(mLoadConnection);

    mChannel = new QWebChannel(this);
    mTutorialBridge = new UBTutorialAPI(mRegistry, mChannel);
    mTutorialBridge->setLayoutSink([this](const QRegion& region) { return applyLayout(region); });
    connect(mTutorialBridge, &UBTutorialAPI::closeRequested, this, &UBTutorialOverlay::stop, Qt::QueuedConnection);

    auto scope = std::make_shared<UBAPIWorkScope>();
    if (auto* board = UBApplication::boardController) {
        scope->adoptDocument(board->activeDocument());
        if (auto* model = UBPersistenceManager::persistenceManager()->mDocumentTreeStructureModel)
            scope->adoptFolder(model->indexForProxy(board->selectedDocument()).parent());
    }
    mOpenBoardBridge = new UBOpenBoardAPI(std::move(scope), mChannel);
    mChannel->registerObject("tutorialBridge", mTutorialBridge);
    mChannel->registerObject("openboardBridge", mOpenBoardBridge);
    mView->page()->setWebChannel(mChannel);

    const bool scriptsAvailable = !mView->page()->scripts().find(QStringLiteral("qwebchannel")).isEmpty()
        || UBWebController::injectScripts(mView, true);
    if (!scriptsAvailable) {
        closeBridges();
        emit started(false, tr("The tutorial resources are missing."));
        return false;
    }

    QWidget* surface = mRegistry->surfaceWidget();
    setGeometry(QRect(surface->mapToGlobal(QPoint(0, 0)), surface->size()));

    // The presentation reports its visible regions as soon as it is ready.
    // Until then the overlay must not intercept any native input.
    setMask(QRegion());

    mLoadConnection = connect(mView, &QWebEngineView::loadFinished, this, [this](bool ok) {
        if (mActive)
            return;
        if (!ok)
        {
            // The overlay never became active: hide it first so that stop()
            // does not report a stop for a session that did not start.
            hide();
            stop();
            emit started(false, tr("The tutorial page could not be loaded."));
            return;
        }
        mActive = true;
        mMapWatchdog->start();
        emit started(true, QString());
    });

    show();
    raise();
    mView->show();
    mView->raise();
    mView->load(QUrl(QStringLiteral("qrc:/tutorials/tuto/index.html")));
    return true;
}

void UBTutorialOverlay::stop()
{
    const bool wasActive = mActive || isVisible();
    mActive = false;
    mMapWatchdog->stop();
    if (mView && mView->page())
        mView->page()->runJavaScript(QStringLiteral("window.__tutorialExit && window.__tutorialExit()"));
    clearMask();
    mVisibleRegion = QRegion();
    hide();
    closeBridges();
    if (mPreviousFocus)
        mPreviousFocus->setFocus();
    if (wasActive)
        emit stopped();
}

bool UBTutorialOverlay::isActive() const
{
    return mActive;
}

QWebEngineView* UBTutorialOverlay::view() const
{
    return mView;
}

void UBTutorialOverlay::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (mView)
        mView->resize(size());
}

void UBTutorialOverlay::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    // A spontaneous hide comes from the window system (for instance a utility
    // window hidden while another application has the focus). Ask for the
    // window again once the event loop settled, but only while OpenBoard is
    // active so the overlay cannot fight the window manager.
    if (event->spontaneous())
        syncVisibility();
}

bool UBTutorialOverlay::applyLayout(const QRegion& region)
{
    if (region.isEmpty()) {
        mVisibleRegion = QRegion();
        clearMask();
        hide();
        return true;
    }
    mVisibleRegion = region;
    setMask(region);
    syncVisibility();
    return true;
}

bool UBTutorialOverlay::hostIsFocused() const
{
    if (qApp->applicationState() != Qt::ApplicationActive)
        return false;
    QWidget* surface = mRegistry ? mRegistry->surfaceWidget() : nullptr;
    if (!surface || !surface->isVisible() || surface->window()->isMinimized())
        return false;
    if (!mUnmanaged)
        return true;
    // Popups and menus do not change the active window. Any other OpenBoard
    // window (a dialog for instance) would open below the unmanaged overlay.
    QWidget* active = QApplication::activeWindow();
    return !active || active == surface->window() || active == this;
}

void UBTutorialOverlay::syncVisibility()
{
    if (hostIsFocused())
        ensureMapped();
    else if (mUnmanaged && isVisible())
        hide();
}

void UBTutorialOverlay::ensureMapped()
{
    if (!mActive || mVisibleRegion.isEmpty() || mRemapPending)
        return;
    QWindow* handle = windowHandle();
    if (isVisible() && handle && handle->isExposed())
        return;
    mRemapPending = true;
    QTimer::singleShot(0, this, [this] {
        mRemapPending = false;
        if (!mActive || mVisibleRegion.isEmpty())
            return;
        // Clearing the iconic state is what actually re-maps the window when
        // the window manager minimised it behind our back.
        if (windowState() != Qt::WindowNoState)
            setWindowState(Qt::WindowNoState);
        // Qt may still consider an unmapped window visible, in which case
        // show() alone is a no-op: cycle the native window to map it again.
        QWindow* window = windowHandle();
        if (isVisible() && window && !window->isExposed())
            hide();
        show();
        raise();
        if (mView) {
            mView->show();
            mView->raise();
        }
    });
}

void UBTutorialOverlay::closeBridges()
{
    if (mLoadConnection) {
        disconnect(mLoadConnection);
        mLoadConnection = QMetaObject::Connection();
    }
    if (mOpenBoardBridge)
        mOpenBoardBridge->close();
    if (mTutorialBridge)
        mTutorialBridge->close();
    if (mView && mView->page())
        mView->page()->setWebChannel(nullptr);
    delete mChannel;
    mChannel = nullptr;
    mTutorialBridge = nullptr;
    mOpenBoardBridge = nullptr;
}
