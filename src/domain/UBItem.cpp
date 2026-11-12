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




#include "UBItem.h"

#include "core/memcheck.h"

#include "domain/UBGraphicsPixmapItem.h"
#include "domain/UBGraphicsTextItem.h"
#include "domain/UBGraphicsSvgItem.h"
#include "domain/UBGraphicsMediaItem.h"
#include "domain/UBGraphicsStrokesGroup.h"
#include "domain/UBGraphicsStroke.h"
#include "domain/UBGraphicsPolygonItem.h"
#include "domain/UBGraphicsGroupContainerItem.h"
#include "domain/UBGraphicsWidgetItem.h"
#include "domain/UBGraphicsScene.h"
#include "tools/UBGraphicsCurtainItem.h"
#include "domain/UBGraphicsItemDelegate.h"

UBItem::UBItem()
    : mUuid(QUuid::createUuid())
    , mRenderingQuality(UBItem::RenderingQualityNormal)
{
    // NOOP
}

UBItem::~UBItem()
{
    if (mRegisteredScene)
        mRegisteredScene->unregisterItemIdentity(this);
}

void UBItem::setUuid(const QUuid& uuid)
{
    if (uuid.isNull() || uuid == mUuid)
        return;

    auto* scene = mRegisteredScene.data();
    auto* item = mRegisteredGraphicsItem;
    if (scene)
        scene->unregisterItemIdentity(this);
    mUuid = uuid;
    if (scene)
        scene->registerItemIdentity(item);
}

UBItem* UBItem::clone(const UBItem* source, ClonePurpose purpose)
{
    if (!source)
        return nullptr;

    auto* copy = source->deepCopy();
    if (!copy)
        return nullptr;
    copy->setUuid(source->uuid());
    copy->setSource(source->sourceUrl(), source->sourceResourceId());

    const auto* sourceGraphics = dynamic_cast<const QGraphicsItem*>(source);
    auto* graphics = dynamic_cast<QGraphicsItem*>(copy);
    if (sourceGraphics && graphics)
    {
        graphics->setTransformOriginPoint(sourceGraphics->transformOriginPoint());
        graphics->setTransform(sourceGraphics->transform());
        graphics->setRotation(sourceGraphics->rotation());
        graphics->setScale(sourceGraphics->scale());
        graphics->setPos(sourceGraphics->pos());
    }
    if (const auto* widget = dynamic_cast<const UBGraphicsWidgetItem*>(source))
        dynamic_cast<UBGraphicsWidgetItem*>(copy)->setSnapshotPath(widget->getSnapshotPath());

    if (purpose == ClonePurpose::Duplicate)
    {
        QSet<UBGraphicsStroke*> strokes;
        QList<QGraphicsItem*> pending;
        if (graphics)
            pending.append(graphics);
        else
            copy->setUuid(QUuid::createUuid());

        while (!pending.isEmpty())
        {
            auto* child = pending.takeLast();
            pending.append(child->childItems());
            if (auto* item = dynamic_cast<UBItem*>(child))
                item->setUuid(QUuid::createUuid());
            if (auto* polygon = dynamic_cast<UBGraphicsPolygonItem*>(child))
            {
                if (auto* stroke = polygon->stroke(); stroke && !strokes.contains(stroke))
                {
                    stroke->setUuid(QUuid::createUuid());
                    strokes.insert(stroke);
                }
            }
            if (auto* widget = dynamic_cast<UBGraphicsWidgetItem*>(child))
            {
                const QUrl snapshot = widget->getSnapshotPath();
                if (snapshot.isLocalFile())
                {
                    const QDir directory = QFileInfo(snapshot.toLocalFile()).dir();
                    widget->setSnapshotPath(QUrl::fromLocalFile(directory.filePath(
                        widget->uuid().toString(QUuid::WithoutBraces) + ".png")));
                }
            }
        }
    }
    return copy;
}

UBGraphicsItem::~UBGraphicsItem()
{
    if (mDelegate!=NULL)
        delete mDelegate;
}

void UBGraphicsItem::setDelegate(UBGraphicsItemDelegate* delegate)
{
    Q_ASSERT(mDelegate==NULL);
    mDelegate = delegate;
}

UBGraphicsItemDelegate *UBGraphicsItem::Delegate() const
{
    return mDelegate;
}

void UBGraphicsItem::assignZValue(QGraphicsItem *item, qreal value)
{
    item->setZValue(value);
    item->setData(UBGraphicsItemData::ItemOwnZValue, value);
}

bool UBGraphicsItem::isFlippable(QGraphicsItem *item)
{
    return item->data(UBGraphicsItemData::ItemFlippable).toBool();
}

bool UBGraphicsItem::isRotatable(QGraphicsItem *item)
{
    return item->data(UBGraphicsItemData::ItemRotatable).toBool();
}

bool UBGraphicsItem::isLocked(QGraphicsItem *item)
{
    return item->data(UBGraphicsItemData::ItemLocked).toBool();
}

bool UBGraphicsItem::isProtected(const QGraphicsItem* item)
{
    if (!item) return false;
    for (auto* parent = item; parent; parent = parent->parentItem())
        if (parent->data(UBGraphicsItemData::ItemLocked).toBool() ||
            parent->data(UBGraphicsItemData::ItemLayerType).toInt() == UBItemLayerType::FixedBackground)
            return true;
    for (auto* child : item->childItems())
        if (dynamic_cast<UBItem*>(child) && isProtected(child)) return true;
    return false;
}

bool UBGraphicsItem::isHiddenOnDisplay(QGraphicsItem *item)
{
    return item->data(UBGraphicsItemData::ItemIsHiddenOnDisplay).toBool();
}

void UBGraphicsItem::detach(QGraphicsItem* item)
{
    if (!item->parentItem()) return;
    const QTransform transform = item->sceneTransform();
    item->setParentItem(nullptr);
    item->setTransformOriginPoint(QPointF());
    item->setRotation(0);
    item->setScale(1);
    item->setPos(QPointF());
    item->setTransform(transform);
}

void UBGraphicsItem::remove(bool canUndo)
{
    if (Delegate())
        Delegate()->remove(canUndo);
}

UBGraphicsItemDelegate *UBGraphicsItem::Delegate(QGraphicsItem *pItem)
{
    const auto* item = dynamic_cast<UBGraphicsItem*>(pItem);
    return item ? item->Delegate() : nullptr;
}
