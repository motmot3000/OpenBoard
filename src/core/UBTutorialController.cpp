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

#include "core/UBTutorialController.h"

#include "board/UBBoardController.h"
#include "board/UBDrawingController.h"
#include "core/UBApplication.h"
#include "core/UBApplicationController.h"
#include "core/UBNativeChange.h"
#include "core/UBPersistenceManager.h"
#include "core/UBSettings.h"
#include "document/UBDocumentController.h"
#include "document/UBDocumentProxy.h"
#include "gui/UBMainWindow.h"
#include "gui/UBTutorialOverlay.h"
#include "gui/UBUiTargetRegistry.h"

#include <QFontDatabase>

namespace
{
// The folder of the dedicated document, kept between sessions for resuming.
const QString kDocumentFolderKey = QStringLiteral("Tutorials/getting-started/documentFolder");
}

UBTutorialController::UBTutorialController(QObject* parent)
    : QObject(parent)
{
    // The cursive school handwriting of the tutorial examples (GE Typo
    // Libre). Registered with the application, not the session, so the
    // tutorial document always renders with it.
    QFontDatabase::addApplicationFont(QStringLiteral(":/tutorials/tuto/fonts/ge_typo_libre.otf"));
}

UBTutorialController::~UBTutorialController()
{
    // The overlay is a top-level child of the main window and would otherwise
    // outlive the registry it observes.
    if (mOverlay)
    {
        mOverlay->stop();
        delete mOverlay;
    }
}

bool UBTutorialController::start()
{
    if (isActive())
        return true;
    if (!openSession())
    {
        emit started(false, tr("The tutorial document could not be opened."));
        return false;
    }
    if (!mRegistry)
        mRegistry = new UBUiTargetRegistry(this);
    if (!mOverlay)
    {
        mOverlay = new UBTutorialOverlay(mRegistry, UBApplication::mainWindow);
        connect(mOverlay, &UBTutorialOverlay::started, this, [this](bool success, const QString& message) {
            if (!success)
                closeSession();
            emit started(success, message);
        });
        // The presentation may close itself (pause, quit): the learner's
        // context is restored whichever side ends the session.
        connect(mOverlay, &UBTutorialOverlay::stopped, this, [this] {
            closeSession();
            emit stopped();
        });
    }
    return mOverlay->start();
}

void UBTutorialController::stop()
{
    if (mOverlay)
        mOverlay->stop();
    closeSession();
}

bool UBTutorialController::isActive() const
{
    return mOverlay && mOverlay->isActive();
}

UBTutorialOverlay* UBTutorialController::overlay() const
{
    return mOverlay;
}

bool UBTutorialController::openSession()
{
    if (mSessionOpen)
        return true;
    auto* board = UBApplication::boardController;
    if (!board)
        return false;
    if (UBApplication::applicationController
        && UBApplication::applicationController->displayMode() != UBApplicationController::Board)
        UBApplication::applicationController->showBoard();

    const auto document = tutorialDocument();
    if (!document)
        return false;

    mUserContext = UserContext();
    mUserContext.document = board->selectedDocument();
    mUserContext.pageIndex = board->activeSceneIndex();
    mUserContext.tool = UBDrawingController::drawingController()->stylusTool();

    if (!board->setActiveDocumentScene(document, 0))
    {
        mUserContext = UserContext();
        return false;
    }
    mSessionOpen = true;
    return true;
}

void UBTutorialController::closeSession()
{
    if (!mSessionOpen)
        return;
    mSessionOpen = false;
    const UserContext context = mUserContext;
    mUserContext = UserContext();

    auto* board = UBApplication::boardController;
    if (!board)
        return;
    board->persistCurrentScene(false, true);
    const auto* model = UBPersistenceManager::persistenceManager()->mDocumentTreeStructureModel;
    // The learner may have deleted their document meanwhile: stay on the
    // tutorial document rather than reopening a stale proxy.
    if (context.document && model && model->indexForProxy(context.document).isValid())
        board->setActiveDocumentScene(context.document, qMax(0, context.pageIndex));
    if (context.tool >= 0)
        UBDrawingController::drawingController()->setStylusTool(
            context.tool, UBNativeChange::system(UBNativeChange::Cause::Reset));
}

std::shared_ptr<UBDocumentProxy> UBTutorialController::tutorialDocument()
{
    auto* persistence = UBPersistenceManager::persistenceManager();
    auto* model = persistence->mDocumentTreeStructureModel;
    if (!model)
        return nullptr;
    auto* settings = UBSettings::settings();
    const QString folder = settings->value(kDocumentFolderKey).toString();
    // A document moved to the trash is not looked up: the lesson restarts in
    // a new one.
    if (!folder.isEmpty())
        if (auto existing = model->findDocumentByFolderName(folder))
            return existing;

    const QModelIndex parent = model->myDocumentsIndex();
    const QString name = model->adjustNameForParentIndex(tr("OpenBoard tutorial"), parent);
    const auto created = persistence->createDocument(model->virtualPathForIndex(parent), name);
    if (!created)
        return nullptr;
    settings->setValue(kDocumentFolderKey, created->documentFolderName());
    return created;
}
