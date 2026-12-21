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

#include "UBGraphicsItemEditUndoCommand.h"
#include "UBGraphicsPolygonItem.h"
#include "UBGraphicsScene.h"
#include "UBGraphicsTextItem.h"
#include "UBResizableGraphicsItem.h"
#include "UBSceneContentChange.h"

namespace
{
    // A selected item stays in the temporary selection layer and takes its own value back once deselected.
    void restack(QGraphicsItem* item, qreal value)
    {
        item->setData(UBGraphicsItemData::ItemOwnZValue, value);
        if (!item->isSelected())
        {
            item->setZValue(value);
        }
    }

    // The native lock also applies to the members of a group.
    void relock(QGraphicsItem* item, bool locked)
    {
        if (auto* delegate = UBGraphicsItem::Delegate(item))
        {
            delegate->lock(locked);
        }
        else
        {
            item->setData(UBGraphicsItemData::ItemLocked, locked);
            item->update();
        }
    }

    void setHideWhenSelectedRecurs(QGraphicsItem* item, bool hide)
    {
        item->setData(UBGraphicsItemData::ItemIsHiddenOnDisplay, hide);
        for (auto* child : item->childItems())
        {
            setHideWhenSelectedRecurs(child, hide);
        }
    }

    // Restores the extended-display visibility layer recursively without touching background items.
    void rehideOnDisplay(QGraphicsItem* item, int layerType, bool hideWhenSelected)
    {
        setHideWhenSelectedRecurs(item, hideWhenSelected);
        if (auto* delegate = UBGraphicsItem::Delegate(item))
        {
            delegate->showHide(layerType != UBItemLayerType::Control);
        }
        else
        {
            item->setData(UBGraphicsItemData::ItemLayerType, layerType);
            item->update();
        }
    }
}

UBGraphicsItemEditUndoCommand::State::State(QGraphicsItem* item)
    : position(item->pos()), transform(item->transform()), origin(item->transformOriginPoint()),
      rotation(item->rotation()), scale(item->scale())
{
    if (auto* resizable = dynamic_cast<UBResizableGraphicsItem*>(item))
        size = resizable->size();
    if (auto* text = dynamic_cast<UBGraphicsTextItem*>(item))
    {
        font = text->font();
        color = text->defaultTextColor();
        darkColor = text->colorOnDarkBackground();
        lightColor = text->colorOnLightBackground();
    }
    if (auto* polygon = dynamic_cast<UBGraphicsPolygonItem*>(item))
    {
        color = polygon->color();
        darkColor = polygon->colorOnDarkBackground();
        lightColor = polygon->colorOnLightBackground();
    }
    if (auto* nativeShape = dynamic_cast<UBGraphicsShapeItem*>(item))
        shape = nativeShape->definition();
    const QVariant ownZ = item->data(UBGraphicsItemData::ItemOwnZValue);
    stackValue = ownZ.isValid() ? ownZ.toReal() : item->zValue();
    locked = item->data(UBGraphicsItemData::ItemLocked).toBool();
    const QVariant layerData = item->data(UBGraphicsItemData::ItemLayerType);
    layerType = layerData.isValid() ? layerData.toInt() : UBItemLayerType::Object;
    hideWhenSelected = item->data(UBGraphicsItemData::ItemIsHiddenOnDisplay).toBool();
}

void UBGraphicsItemEditUndoCommand::State::apply(QGraphicsItem* item) const
{
    item->setPos(position);
    item->setTransform(transform);
    item->setTransformOriginPoint(origin);
    item->setRotation(rotation);
    item->setScale(scale);
    if (auto* text = dynamic_cast<UBGraphicsTextItem*>(item))
    {
        text->setFont(font);
        text->setDefaultTextColor(color);
        text->setColorOnDarkBackground(darkColor);
        text->setColorOnLightBackground(lightColor);
        text->setTextWidth(size.width());
        text->setTextHeight(size.height());
    }
    else if (auto* resizable = dynamic_cast<UBResizableGraphicsItem*>(item))
        resizable->resize(size);
    if (auto* nativeShape = dynamic_cast<UBGraphicsShapeItem*>(item))
        nativeShape->setDefinition(shape);
    if (auto* polygon = dynamic_cast<UBGraphicsPolygonItem*>(item))
    {
        polygon->setColor(color);
        polygon->setColorOnDarkBackground(darkColor);
        polygon->setColorOnLightBackground(lightColor);
    }
    if (auto* delegate = UBGraphicsItem::Delegate(item))
        delegate->positionHandles();
    if (auto* scene = dynamic_cast<UBGraphicsScene*>(item->scene()))
        scene->setModified(true);
}

UBGraphicsItemEditUndoCommand::UBGraphicsItemEditUndoCommand(QGraphicsItem* item, const State& before, bool textEdited)
    : UBGraphicsItemEditUndoCommand(QList<QGraphicsItem*>{item}, QList<State>{before})
{
    mTextEdited = textEdited;
}

UBGraphicsItemEditUndoCommand::UBGraphicsItemEditUndoCommand(const QList<QGraphicsItem*>& items, const QList<State>& before)
    : mItems(items), mBefore(before)
{
    for (auto* item : items) mAfter.append(State(item));
}

void UBGraphicsItemEditUndoCommand::undo()
{
    UBSceneContentChange change(dynamic_cast<UBGraphicsScene*>(mItems.first()->scene()),
                                UBNativeChange::system(UBNativeChange::Cause::Undo));
    if (mTextEdited)
        static_cast<UBGraphicsTextItem*>(mItems.first())->document()->undo();
    for (int index = 0; index < mItems.size(); ++index)
    {
        mBefore[index].apply(mItems[index]);
        // Only the stacking and lock this edit changed are restored, so later native changes are kept.
        if (mBefore[index].stackValue != mAfter[index].stackValue)
        {
            restack(mItems[index], mBefore[index].stackValue);
        }
        if (mBefore[index].locked != mAfter[index].locked)
        {
            relock(mItems[index], mBefore[index].locked);
        }
        if (mBefore[index].layerType != mAfter[index].layerType
            || mBefore[index].hideWhenSelected != mAfter[index].hideWhenSelected)
        {
            rehideOnDisplay(mItems[index], mBefore[index].layerType, mBefore[index].hideWhenSelected);
        }
    }
}

void UBGraphicsItemEditUndoCommand::redo()
{
    if (mFirstRedo)
    {
        mFirstRedo = false;
        return;
    }
    UBSceneContentChange change(dynamic_cast<UBGraphicsScene*>(mItems.first()->scene()),
                                UBNativeChange::system(UBNativeChange::Cause::Redo));
    if (mTextEdited)
        static_cast<UBGraphicsTextItem*>(mItems.first())->document()->redo();
    for (int index = 0; index < mItems.size(); ++index)
    {
        mAfter[index].apply(mItems[index]);
        if (mBefore[index].stackValue != mAfter[index].stackValue)
        {
            restack(mItems[index], mAfter[index].stackValue);
        }
        if (mBefore[index].locked != mAfter[index].locked)
        {
            relock(mItems[index], mAfter[index].locked);
        }
        if (mBefore[index].layerType != mAfter[index].layerType
            || mBefore[index].hideWhenSelected != mAfter[index].hideWhenSelected)
        {
            rehideOnDisplay(mItems[index], mAfter[index].layerType, mAfter[index].hideWhenSelected);
        }
    }
}

UBGraphicsBackgroundUndoCommand::UBGraphicsBackgroundUndoCommand(std::shared_ptr<UBGraphicsScene> scene,
                                                                 QGraphicsItem* item,
                                                                 QGraphicsItem* previousBackground,
                                                                 bool setToBackground,
                                                                 int itemLayerType,
                                                                 itemLayerType::Enum zLayerType,
                                                                 qreal zValue)
    : mScene(std::move(scene))
    , mItem(item)
    , mPreviousBackground(previousBackground)
    , mSetToBackground(setToBackground)
    , mItemLayerType(itemLayerType)
    , mZLayerType(zLayerType)
    , mZValue(zValue)
{
}

void UBGraphicsBackgroundUndoCommand::undo()
{
    if (!mScene || !mItem)
    {
        return;
    }
    UBSceneContentChange change(mScene.get(), UBNativeChange::system(UBNativeChange::Cause::Undo));
    if (mSetToBackground)
    {
        if (mScene->isBackgroundObject(mItem))
        {
            mScene->unsetBackgroundObject();
        }
        mScene->assignObjectLayer(mItem, mItemLayerType, mZLayerType, mZValue);
        if (mPreviousBackground)
        {
            mScene->setAsBackgroundObject(mPreviousBackground);
        }
    }
    else
    {
        mItem->setSelected(false);
        mScene->setAsBackgroundObject(mItem, false);
    }
    mScene->updateSelectionFrame();
    mScene->setModified(true);
}

void UBGraphicsBackgroundUndoCommand::redo()
{
    if (mFirstRedo)
    {
        mFirstRedo = false;
        return;
    }
    if (!mScene || !mItem)
    {
        return;
    }
    UBSceneContentChange change(mScene.get(), UBNativeChange::system(UBNativeChange::Cause::Redo));
    if (mSetToBackground)
    {
        mItem->setSelected(false);
        mScene->setAsBackgroundObject(mItem, false);
    }
    else
    {
        if (mScene->isBackgroundObject(mItem))
        {
            mScene->unsetBackgroundObject();
        }
        mScene->assignObjectLayer(mItem, mItemLayerType, mZLayerType, mZValue);
    }
    mScene->updateSelectionFrame();
    mScene->setModified(true);
}
