/*
 * Copyright (C) 2015-2022 Département de l'Instruction Publique (DIP-SEM)
 *
 * Copyright (C) 2013 Open Education Foundation
 *
 * Copyright (C) 2010-2013 Groupement d'Intérêt Public pour
 * l'Education Numérique en Afrique (GIP ENA)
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




#include <QtGui>
#include <QWebChannel>
#include <QWebEngineView>
#include <QWebEnginePage>
#include <QWebEngineSettings>

#include "UBToolWidget.h"
#include "api/core/UBAPIHostProfile.h"
#include "api/core/UBAPIWidgetHost.h"
#include "api/core/UBAPIWorkScope.h"
#include "api/openboard/UBOpenBoardAPI.h"
#include "board/UBBoardController.h"
#include "board/UBDrawingController.h"
#include "core/UBApplication.h"
#include "core/UBSettings.h"
#include "domain/UBGraphicsScene.h"
#include "domain/UBGraphicsWidgetItem.h"
#include "domain/UBWebEngineView.h"
#include "web/UBWebController.h"
#include "web/simplebrowser/webpage.h"

#include "core/memcheck.h"


QPixmap* UBToolWidget::sClosePixmap = 0;
QPixmap* UBToolWidget::sUnpinPixmap = 0;


UBToolWidget::UBToolWidget(UBGraphicsWidgetItem *pWidget, QWidget *pParent)
    : QWidget(pParent, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint)
    , mWebView(0)
    , mToolWidget(pWidget)
    , mShouldMoveWidget(false)
    , mContentMargin(0)
    , mFrameWidth(0)

{
    initialize();
    registerAPI();
    mWebView->load(mToolWidget->mainHtml());
}

UBToolWidget::~UBToolWidget()
{
    if (mOpenBoardAPI)
    {
        mOpenBoardAPI->close();
    }
    if (mWebView && mWebView->page())
    {
        mWebView->page()->setWebChannel(nullptr);
    }
}

void UBToolWidget::initialize()
{
    if (!sClosePixmap)
        sClosePixmap = new QPixmap(":/images/close.svg");

    if(!sUnpinPixmap)
        sUnpinPixmap = new QPixmap(":/images/unpin.svg");

    std::shared_ptr<UBGraphicsScene> wscene = mToolWidget->scene();
    if (wscene)
    {
        wscene->removeItemFromDeletion(mToolWidget);
        wscene->removeItem(mToolWidget);
    }

    mWebView = new UBWebEngineView();

    // create the page using a profile
    QWebEngineProfile* profile = UBApplication::webController->webProfile();
    mWebView->setPage(new WebPage(profile, mWebView));

    mWebView->setAttribute(Qt::WA_TranslucentBackground);
    mWebView->page()->setBackgroundColor(QColor(Qt::transparent));

    mWebView->installEventFilter(this);

    mFrameWidth = UBSettings::settings()->objectFrameWidth;
    mContentMargin = sClosePixmap->width() / 2 + mFrameWidth;
    setLayout(new QVBoxLayout());
    layout()->setContentsMargins(mContentMargin, mContentMargin, mContentMargin, mContentMargin);
    layout()->addWidget(mWebView);

    setFixedSize(mToolWidget->boundingRect().width() + mContentMargin * 2, mToolWidget->boundingRect().height() + mContentMargin * 2);

    mWebView->setAcceptDrops(false);
    mWebView->settings()->setAttribute(QWebEngineSettings::PluginsEnabled, true);
    mWebView->setAttribute(Qt::WA_OpaquePaintEvent, false);
}


bool UBToolWidget::eventFilter(QObject *obj, QEvent *event)
{
    if (mShouldMoveWidget && obj == mWebView && event->type() == QEvent::MouseMove)
    {
        QMouseEvent *mouseMoveEvent = static_cast<QMouseEvent*>(event);

        if (mouseMoveEvent->buttons() & Qt::LeftButton)
        {
            move(pos() - mMousePressPos + mWebView->mapTo(this, mouseMoveEvent->pos()));

            event->accept();
            return true;
        }
    }

    // standard event processing
    return QWidget::eventFilter(obj, event);
}

void UBToolWidget::mousePressEvent(QMouseEvent *event)
{
    QWidget::mousePressEvent(event);

    /* did webkit consume the mouse press ? */
    mShouldMoveWidget = !event->isAccepted() && (event->buttons() & Qt::LeftButton);
    mMousePressPos = event->pos();
    event->accept();
    update();
}

void UBToolWidget::mouseMoveEvent(QMouseEvent *event)
{
    if(mShouldMoveWidget && (event->buttons() & Qt::LeftButton)) {
        move(pos() - mMousePressPos + event->pos());
        event->accept();
    }
    QWidget::mouseMoveEvent(event);
}

void UBToolWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (mShouldMoveWidget)
    {
        // partial workaround for QTBUG-109068 to forward the position of the widget
        // to the QWebEngineView
        QSize actualSize = mWebView->size();
        mWebView->resize(actualSize - QSize(1,1));
        mWebView->resize(actualSize);
        mShouldMoveWidget = false;
    }

    if (event->pos().x() >= 0 && event->pos().x() < sClosePixmap->width() && event->pos().y() >= 0 && event->pos().y() < sClosePixmap->height()) {
        UBApplication::boardController->removeTool(this);
        event->accept();
    }
    else if (mToolWidget->canBeContent() && event->pos().x() >= mContentMargin && event->pos().x() < mContentMargin + sUnpinPixmap->width() && event->pos().y() >= 0 && event->pos().y() < sUnpinPixmap->height()) {
        UBApplication::boardController->moveToolWidgetToScene(this);
        event->accept();
    }
    else
        QWidget::mouseReleaseEvent(event); /* don't propgate to parent, the widget is deleted in UBApplication */

}

void UBToolWidget::enterEvent(UB::EnterEvent *event)
{
    Q_UNUSED(event)

    const int tool = UBDrawingController::drawingController()->stylusTool();
    const bool isPointing = tool == UBStylusTool::Selector || tool == UBStylusTool::Play;

    if (mOpenBoardAPI && isPointing)
    {
        mOpenBoardAPI->notifyWidgetEntered();
    }
}

void UBToolWidget::leaveEvent(QEvent* event)
{
    Q_UNUSED(event)

    auto pos = mapFromGlobal(QCursor::pos());

    // only send leave event if cursor is actually outside of widget
    if (mOpenBoardAPI && !rect().contains(pos))
    {
        mOpenBoardAPI->notifyWidgetLeft();
    }
}

void UBToolWidget::paintEvent(QPaintEvent *event)
{
    QWidget::paintEvent(event);

    //if (isActiveWindow())
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(127, 127, 127, 127));

        painter.drawRoundedRect(QRectF(sClosePixmap->width() / 2
                                     , sClosePixmap->height() / 2
                                     , width() - sClosePixmap->width()
                                     , mFrameWidth)
                                     , mFrameWidth / 2
                                     , mFrameWidth / 2);

        painter.drawPixmap(0, 0, *sClosePixmap);

        if (mToolWidget->canBeContent())
            painter.drawPixmap(mContentMargin, 0, *sUnpinPixmap);
    }
}

void UBToolWidget::registerAPI()
{
    QWebChannel* channel = new QWebChannel(mWebView->page());
    mWebView->page()->setWebChannel(channel);

    mApiScope = std::make_shared<UBAPIWorkScope>();
    if (UBApplication::boardController)
    {
        mApiScope->setScopedDocument(UBApplication::boardController->activeDocument());
    }

    const UBAPIHostProfile profile = (mToolWidget && mToolWidget->apiHostProfile() == UBAPIHostProfile::WidgetHtml)
        ? UBAPIHostProfile::WidgetHtml
        : UBAPIHostProfile::WidgetTool;

    mOpenBoardAPI = new UBOpenBoardAPI(mApiScope, channel, profile);

    UBAPIWidgetHost host;
    host.widgetItem = mToolWidget;
    host.webView = mWebView;
    host.placement = QStringLiteral("tool");
    host.resizeHost = [this](const QSizeF& size)
    {
        if (mToolWidget)
        {
            mToolWidget->resize(size);
        }
        setFixedSize(qRound(size.width()) + mContentMargin * 2,
                     qRound(size.height()) + mContentMargin * 2);
    };
    mOpenBoardAPI->setWidgetHost(std::move(host));

    channel->registerObject(QStringLiteral("openboardBridge"), mOpenBoardAPI);
    UBWebController::injectScripts(mWebView, true, true, mOpenBoardAPI->buildLegacyPreload());

    // Keep the tool widget scoped to whichever board document is currently active.
    connect(UBApplication::boardController, &UBBoardController::activeSceneChanged, this, [this]()
    {
        if (mApiScope && UBApplication::boardController)
        {
            mApiScope->setScopedDocument(UBApplication::boardController->activeDocument());
        }
    });
}

UBGraphicsWidgetItem* UBToolWidget::toolWidget() const
{
    return mToolWidget;
}

QPoint UBToolWidget::naturalCenter() const
{
    if (mWebView)
        return mWebView->geometry().center();
    else
        return QPoint(0, 0);
}

void UBToolWidget::remove()
{
    if (mOpenBoardAPI)
    {
        mOpenBoardAPI->notifyWidgetRemoving();
        mOpenBoardAPI->close();
    }
    mToolWidget = nullptr;
    mWebView->hideWebPage();
    mWebView->closeInspector();
    hide();
    deleteLater();
}

void UBToolWidget::centerOn(const QPoint& pos)
{
    QWidget::move(pos - QPoint(width() / 2, height() / 2));
}
