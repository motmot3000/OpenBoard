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

#include "board/UBBoardController.h"
#include "board/UBBoardView.h"
#include "core/UBApplication.h"
#include "core/UBApplicationProfile.h"
#include "domain/UBGraphicsItemDelegate.h"
#include "domain/UBGraphicsMediaItem.h"
#include "domain/UBGraphicsPolygonItem.h"
#include "domain/UBGraphicsScene.h"
#include "domain/UBGraphicsShapeItem.h"
#include "domain/UBGraphicsStroke.h"
#include "domain/UBGraphicsStrokesGroup.h"
#include "domain/UBGraphicsTextItem.h"
#include "domain/UBSceneContentChange.h"
#include "gui/UBMainWindow.h"

bool UBAPITestBridge::runContentInteraction(const QString& action)
{
    const auto scene = UBApplication::boardController->activeScene();
    if (!UBApplicationProfile::current() || !scene)
        return false;

    if (action == "finishPen")
    {
        if (!mGestureScene || mGestureScene != scene.get())
            return false;
        for (int point = 1; point <= 18; ++point)
            mGestureScene->inputDeviceMove(QPointF(-200 + point * 25, 80));
        mGestureScene->inputDeviceRelease();
        mGestureScene.clear();
        return true;
    }
    if (mGestureScene || scene->isContentChangeInProgress())
        return false;

    if (action == "resizeView")
    {
        auto* view = UBApplication::boardController->controlView();
        const auto original = view->size();
        view->resize(original + QSize(32, 16));
        view->resize(original);
        return true;
    }
    if (action == "beginPen")
    {
        UBApplication::mainWindow->actionPen->trigger();
        mGestureScene = scene.get();
        scene->inputDevicePress(QPointF(-250, 80), 1.0, Qt::NoModifier, UBNativeChange::user());
        scene->inputDeviceMove(QPointF(-200, 80));
        return true;
    }
    if (action == "marker" || action == "erase")
    {
        const bool erasing = action == "erase";
        (erasing ? UBApplication::mainWindow->actionEraser : UBApplication::mainWindow->actionMarker)->trigger();
        scene->inputDevicePress(erasing ? QPointF(0, 0) : QPointF(-250, 180),
                                1.0, Qt::NoModifier, UBNativeChange::user());
        for (int point = 1; point <= 20; ++point)
            scene->inputDeviceMove(erasing ? QPointF(0, point * 12.5) : QPointF(-250 + point * 25, 180));
        scene->inputDeviceRelease();
        return true;
    }
    if (action == "undo" || action == "redo")
    {
        auto* nativeAction = action == "undo" ? UBApplication::mainWindow->actionUndo : UBApplication::mainWindow->actionRedo;
        if (!nativeAction->isEnabled())
            return false;
        nativeAction->trigger();
        return true;
    }
    if (action == "selectPen" || action == "movePen")
    {
        for (auto* item : scene->items())
        {
            auto* polygon = dynamic_cast<UBGraphicsPolygonItem*>(item);
            if (!polygon || !polygon->stroke() || polygon->stroke()->drawingTool() != "pen" || !polygon->strokesGroup())
                continue;
            auto* group = polygon->strokesGroup();
            UBSceneContentChange change(scene.get(), UBNativeChange::user());
            if (action == "selectPen")
            {
                scene->clearSelection();
                group->setSelected(true);
            }
            else
            {
                group->Delegate()->startUndoStep();
                group->setPos(group->pos() + QPointF(30, 25));
                group->Delegate()->commitUndoStep();
            }
            return true;
        }
    }
    return false;
}

bool UBAPITestBridge::runShapeInteraction(const QString& objectId, const QString& action)
{
    if (action == "release")
    {
        if (!mShapeGesture)
        {
            return false;
        }
        mShapeGesture.reset();
        return true;
    }
    const auto scene = UBApplication::boardController->activeScene();
    if (!UBApplicationProfile::current() || !scene || scene->isContentChangeInProgress())
        return false;
    auto* item = dynamic_cast<UBGraphicsShapeItem*>(scene->itemForUuid(QUuid(objectId)));
    if (!item || !QStringList{"select", "move", "resize", "rotate"}.contains(action))
        return false;
    if (action == "select")
    {
        UBSceneContentChange change(scene.get(), UBNativeChange::user());
        scene->clearSelection();
        item->setSelected(true);
    }
    else
    {
        // Stays open until "release", like a drag on the board.
        mShapeGesture = std::make_unique<UBSceneContentChange>(scene.get(), UBNativeChange::user(),
                                                               UBGraphicsScene::ContentGesture::Manipulation);
        item->Delegate()->startUndoStep();
        if (action == "move")
            item->setPos(item->pos() + QPointF(30, 25));
        else if (action == "resize")
            item->setTransform(QTransform::fromScale(1.5, 0.75), true);
        else
            item->setTransform(QTransform().rotate(27), true);
        item->Delegate()->commitUndoStep();
    }
    return true;
}

bool UBAPITestBridge::runObjectInteraction(const QStringList& objectIds, const QString& action)
{
    const auto scene = UBApplication::boardController->activeScene();
    if (!UBApplicationProfile::current() || !scene || scene->isContentChangeInProgress()) return false;
    QList<QGraphicsItem*> items;
    for (const auto& id : objectIds)
    {
        QGraphicsItem* item = scene->itemForUuid(QUuid(id));
        if (!item)
            for (auto* candidate : scene->items())
                if (auto* polygon = dynamic_cast<UBGraphicsPolygonItem*>(candidate))
                    if (polygon->stroke() && polygon->stroke()->uuid() == QUuid(id)) { item = polygon->strokesGroup(); break; }
        if (!item) return false;
        if (!items.contains(item)) items.append(item);
    }
    if (items.isEmpty()) return false;
    UBSceneContentChange change(scene.get(), UBNativeChange::user());
    if (action == "group")
    {
        auto* group = scene->createGroup(items);
        group->setTransform(QTransform().rotate(19).scale(1.2, 0.8));
        group->setPos(13.25, -7.125);
        return true;
    }
    if (action == "lock" || action == "unlock")
    {
        for (auto* item : items) item->setData(UBGraphicsItemData::ItemLocked, action == "lock");
        return true;
    }
    if (action == "type")
    {
        auto* text = dynamic_cast<UBGraphicsTextItem*>(items.first());
        if (!text) return false;
        QTextCursor cursor(text->document());
        cursor.movePosition(QTextCursor::End);
        cursor.insertText(" native");
        return true;
    }
    if (action == "delete")
    {
        for (auto* item : items) if (auto* delegate = UBGraphicsItem::Delegate(item)) delegate->remove();
        return true;
    }
    if (action == "front" || action == "back")
    {
        const auto destination = action == "front" ? UBZLayerController::top : UBZLayerController::bottom;
        for (auto* item : items)
        {
            scene->changeZLevelTo(item, destination, true);
        }
        return true;
    }
    if (action == "playback")
    {
        auto* media = dynamic_cast<UBGraphicsMediaItem*>(items.first());
        if (!media)
        {
            return false;
        }
        // Same slot as the play/pause button of the media toolbar.
        media->togglePlayPause();
        return true;
    }
    if (action == "clear") { scene->clearContent(UBGraphicsScene::clearItemsAndAnnotations); return true; }
    return false;
}
