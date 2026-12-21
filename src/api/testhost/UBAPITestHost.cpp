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

#include <QAction>
#include <QCloseEvent>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWebChannel>
#include <QWebEnginePage>
#include <QWebEngineProfile>
#include <QWebEngineView>

#include "api/openboard/UBOpenBoardAPI.h"
#include "api/core/UBAPIWorkScope.h"
#include "board/UBBoardController.h"
#include "core/UBApplication.h"
#include "core/UBApplicationProfile.h"
#include "core/UBPersistenceManager.h"
#include "document/UBDocument.h"
#include "document/UBDocumentController.h"
#include "document/UBDocumentProxy.h"
#include "document/UBDocumentToc.h"
#include "domain/UBGraphicsScene.h"
#include "domain/UBGraphicsTextItem.h"
#include "domain/UBSceneContentChange.h"
#include "gui/UBMainWindow.h"
#include "web/UBWebController.h"

namespace
{
    const QUrl hostUrl("qrc:/api-test/index.html");

    class TestPage final : public QWebEnginePage
    {
    public:
        TestPage(QWebEngineProfile* profile, QObject* parent)
            : QWebEnginePage(profile, parent)
        {
        }

    protected:
        bool acceptNavigationRequest(const QUrl& url, NavigationType, bool mainFrame) override
        {
            return mainFrame && url == hostUrl;
        }

        QWebEnginePage* createWindow(WebWindowType) override
        {
            return nullptr;
        }

        void javaScriptConsoleMessage(JavaScriptConsoleMessageLevel level, const QString& message,
                                      int line, const QString& source) override
        {
            if (level == ErrorMessageLevel)
                qWarning() << "API test JavaScript:" << source << line << message;
        }
    };
}

UBAPITestBridge::UBAPITestBridge(bool smokeMode, QObject* parent)
    : QObject(parent)
    , mSmokeMode(smokeMode)
{
}

UBAPITestBridge::~UBAPITestBridge()
{
    if (mGestureScene)
        mGestureScene->inputDeviceRelease();
    if (!mBlockedDocumentPath.isEmpty() && !setPageStorageBlocked(false))
        qWarning() << "Could not restore the API test document's TOC.";
}

bool UBAPITestBridge::smokeMode() const
{
    return mSmokeMode;
}

void UBAPITestBridge::setApi(UBOpenBoardAPI* api)
{
    mApi = api;
}

void UBAPITestBridge::activatePen()
{
    UBApplication::mainWindow->actionPen->trigger();
}

bool UBAPITestBridge::setPageStorageBlocked(bool blocked)
{
    if (!blocked)
    {
        if (mBlockedDocumentPath.isEmpty())
            return true;
        const QDir directory(mBlockedDocumentPath);
        if (!QDir().rmdir(directory.filePath("toc.json")) ||
            !QFile::rename(directory.filePath(".api-test-toc.json"), directory.filePath("toc.json")))
            return false;
        mBlockedDocumentPath.clear();
        return true;
    }
    if (!mBlockedDocumentPath.isEmpty())
        return true;
    const auto* profile = UBApplicationProfile::current();
    const auto document = UBApplication::boardController->activeDocument();
    if (!profile || !document)
        return false;
    const QDir directory(document->proxy()->persistencePath());
    if (!directory.canonicalPath().startsWith(QDir(profile->rootPath()).canonicalPath() + "/"))
        return false;
    if (!QFile::rename(directory.filePath("toc.json"), directory.filePath(".api-test-toc.json")))
        return false;
    if (!directory.mkdir("toc.json"))
    {
        QFile::rename(directory.filePath(".api-test-toc.json"), directory.filePath("toc.json"));
        return false;
    }
    mBlockedDocumentPath = directory.path();
    return true;
}

QJsonObject UBAPITestBridge::pageStorageState() const
{
    const auto document = UBApplication::boardController->activeDocument();
    if (!document)
        return {};
    const QDir directory(document->proxy()->persistencePath());
    QFile file(directory.filePath("toc.json"));
    QJsonObject toc;
    if (file.open(QIODevice::ReadOnly))
        toc = QJsonDocument::fromJson(file.readAll()).object();
    return {{"pageFiles", QJsonArray::fromStringList(directory.entryList({"page*.svg"}, QDir::Files, QDir::Name))},
            {"toc", toc}};
}

QString UBAPITestBridge::seedPageContent()
{
    const auto scene = UBApplication::boardController->activeScene();
    if (!UBApplicationProfile::current() || !scene)
        return {};
    auto* item = scene->addText(QStringLiteral("Page-copy fixture"), QPointF(37, 59));
    return item ? item->uuid().toString(QUuid::WithoutBraces) : QString{};
}

QJsonObject UBAPITestBridge::pageContent(const QString& pageId) const
{
    const auto document = UBApplication::boardController->activeDocument();
    if (!UBApplicationProfile::current() || !document)
        return {};
    const auto index = document->toc()->findUuid(QUuid(pageId));
    if (index < 0)
        return {};
    const auto scene = document->loadScene(index, false);
    if (!scene)
        return {};
    QJsonArray objects;
    for (auto* item : scene->items())
    {
        if (auto* text = qgraphicsitem_cast<UBGraphicsTextItem*>(item))
            objects.append(QJsonObject{{"objectId", text->uuid().toString(QUuid::WithoutBraces)},
                                       {"text", text->toPlainText()}, {"x", text->scenePos().x()}, {"y", text->scenePos().y()}});
    }
    return {{"pageId", scene->uuid().toString(QUuid::WithoutBraces)}, {"objects", objects}};
}

bool UBAPITestBridge::armPageConfirmation(const QString& outcome)
{
    if (!UBApplicationProfile::current() || mConfirmationTimer ||
        !QStringList{"accept", "cancel", "changeRevision"}.contains(outcome))
        return false;
    const auto document = UBApplication::boardController->activeDocument();
    if (!document)
        return false;
    auto* timer = new QTimer(this);
    mConfirmationTimer = timer;
    connect(timer, &QTimer::timeout, this, [this, timer, document, outcome, attempts = 0]() mutable
    {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (!box || box->parentWidget() != UBApplication::mainWindow)
        {
            if (++attempts < 200)
                return;
            timer->stop();
            mConfirmationTimer = nullptr;
            timer->deleteLater();
            return;
        }
        timer->stop();
        mConfirmationTimer = nullptr;
        if (outcome == "changeRevision")
        {
            // Simulate an external structural change during the modal event loop.
            document->toc()->move(0, 1);
            document->toc()->move(1, 0);
            if (!document->toc()->save())
                qWarning() << "Could not persist the confirmation revision fixture.";
        }
        const auto role = outcome == "cancel" ? QMessageBox::NoRole : QMessageBox::YesRole;
        for (auto* button : box->buttons())
        {
            if (box->buttonRole(button) == role)
            {
                button->click();
                break;
            }
        }
        timer->deleteLater();
    });
    timer->start(25);
    return true;
}

void UBAPITestBridge::report(bool success, const QString& message)
{
    emit reported(success, message);
}

UBAPITestHost::UBAPITestHost(bool smokeMode)
    : QWidget(nullptr, Qt::Tool)
    , mSmokeMode(smokeMode)
{
    Q_ASSERT(UBApplicationProfile::current());
    setWindowTitle(tr("OpenBoard API Development Host"));
    resize(700, 580);

    auto* layout = new QVBoxLayout(this);
    mStatus = new QLabel(tr("Isolated profile: %1").arg(UBApplicationProfile::current()->rootPath()), this);
    mStatus->setWordWrap(true);
    layout->addWidget(mStatus);
    auto* reload = new QPushButton(tr("Reload API context"), this);
    layout->addWidget(reload);

    auto* profile = new QWebEngineProfile(this);
    mView = new QWebEngineView(this);
    mView->setContextMenuPolicy(Qt::NoContextMenu);
    auto* page = new TestPage(profile, mView);
    mView->setPage(page);
    layout->addWidget(mView);

    connect(reload, &QPushButton::clicked, mView, &QWebEngineView::reload);
    connect(mView, &QWebEngineView::loadStarted, this, &UBAPITestHost::resetBridge);
    connect(mView, &QWebEngineView::loadFinished, this, [this](bool success)
    {
        if (!success)
            complete(false, "The internal API test page could not be loaded.");
    });
    connect(page, &QWebEnginePage::renderProcessTerminated, this, [this]
    {
        if (mBridge)
            mBridge->close();
        complete(false, "The API renderer terminated.");
    });
    mTimeout.setSingleShot(true);
    connect(&mTimeout, &QTimer::timeout, this, [this]
    {
        complete(false, "The native API smoke test timed out.");
    });

    if (!UBWebController::injectScripts(mView, true))
    {
        QTimer::singleShot(0, this, [this]
        {
            complete(false, "API integration resources are missing. Install this build before running the host.");
        });
        return;
    }

    resetBridge();
    if (mSmokeMode)
        mTimeout.start(240000);
    mView->setUrl(hostUrl);
}

UBAPITestHost::~UBAPITestHost()
{
    if (mBridge)
        mBridge->close();
    // Pages must be destroyed before their off-the-record profile.
    delete mView;
}

void UBAPITestHost::resetBridge()
{
    if (mBridge)
        mPreviousConnection = mBridge->connectionId();
    mView->page()->setWebChannel(nullptr);
    if (mBridge)
        mBridge->close();
    delete mChannel.data();

    mChannel = new QWebChannel(mView->page());
    auto scope = std::make_shared<UBAPIWorkScope>();
    scope->adoptDocument(UBApplication::boardController->activeDocument());
    auto* model = UBPersistenceManager::persistenceManager()->mDocumentTreeStructureModel;
    scope->adoptFolder(model->indexForProxy(UBApplication::boardController->selectedDocument()).parent());
    mBridge = new UBOpenBoardAPI(std::move(scope), mChannel, UBAPIHostProfile::TestHost);
    auto* fixture = new UBAPITestBridge(mSmokeMode, mChannel);
    fixture->setApi(mBridge);
    connect(fixture, &UBAPITestBridge::reported, this, &UBAPITestHost::report);
    mChannel->registerObject("openboardBridge", mBridge);
    mChannel->registerObject("testHost", fixture);
    mView->page()->setWebChannel(mChannel);
}

void UBAPITestHost::report(bool success, const QString& message)
{
    if (mFinished)
        return;
    if (!success || !mBridge || mBridge->connectionId() == mPreviousConnection)
    {
        complete(false, success ? "Reload did not create a new native API context." : message);
        return;
    }

    ++mSuccessfulPasses;
    if (mSmokeMode && mSuccessfulPasses == 1)
    {
        mTimeout.start(240000);
        QTimer::singleShot(0, mView, &QWebEngineView::reload);
        return;
    }
    complete(true, message);
}

void UBAPITestHost::complete(bool success, const QString& message)
{
    if (mFinished)
        return;
    mFinished = mSmokeMode;
    mTimeout.stop();
    mStatus->setText(message);
    if (success)
        qInfo() << "API test passed:" << message;
    else
        qCritical() << "API test failed:" << message;

    if (mSmokeMode)
    {
        QTimer::singleShot(0, this, [this, success]
        {
            emit finished(success ? EXIT_SUCCESS : EXIT_FAILURE);
        });
    }
}

void UBAPITestHost::closeEvent(QCloseEvent* event)
{
    if (mBridge)
        mBridge->close();
    if (mSmokeMode && !mFinished)
        complete(false, "The API test host was closed before completion.");
    QWidget::closeEvent(event);
}
