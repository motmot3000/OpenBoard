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




#include "UBCoreGraphicsScene.h"

#include "domain/UBGraphicsGroupContainerItem.h"

#include "core/memcheck.h"

UBCoreGraphicsScene::UBCoreGraphicsScene(QObject * parent)
    : QGraphicsScene ( parent  )
    , mIsModified(false)
{
    //NOOP
}

UBCoreGraphicsScene::~UBCoreGraphicsScene()
{
    for (auto* item : mItemsByUuid)
    {
        item->mRegisteredScene.clear();
        item->mRegisteredGraphicsItem = nullptr;
    }
    mItemsByUuid.clear();

    // Qt owns attached items and their children. Only detached roots need manual cleanup.
    QSet<QGraphicsItem*> detachedRoots;
    for (auto* item : mItemsToDelete)
    {
        while (item->parentItem())
            item = item->parentItem();
        if (!item->scene())
            detachedRoots.insert(item);
    }
    mItemsToDelete.clear();
    qDeleteAll(detachedRoots);
}

void UBCoreGraphicsScene::addItem(QGraphicsItem* item)
{
    addItemToDeletion(item);

    if (item->type() == UBGraphicsGroupContainerItem::Type && item->childItems().count()) {
        foreach (QGraphicsItem *curItem, item->childItems()) {
            removeItemFromDeletion(curItem);
        }
    }

    if (item->scene() != this)
        QGraphicsScene::addItem(item);

    registerItemIdentity(item);
}


void UBCoreGraphicsScene::removeItem(QGraphicsItem* item, bool forceDelete)
{
    unregisterItemTree(item);

    QGraphicsScene::removeItem(item);
    if (forceDelete)
    {
        deleteItem(item);
    }
}

bool UBCoreGraphicsScene::deleteItem(QGraphicsItem* item)
{
    if(mItemsToDelete.contains(item))
    {
        for (auto it = mItemsToDelete.begin(); it != mItemsToDelete.end();)
            it = (*it == item || item->isAncestorOf(*it)) ? mItemsToDelete.erase(it) : ++it;
        delete item;
        item = NULL;
        return true;
    }
    else
        return false;
}

void UBCoreGraphicsScene::removeItemFromDeletion(QGraphicsItem *item)
{
    if(NULL != item){
        mItemsToDelete.remove(item);
    }
}

void UBCoreGraphicsScene::addItemToDeletion(QGraphicsItem *item)
{
    if (item) {
        mItemsToDelete.insert(item);
    }
}

QGraphicsItem* UBCoreGraphicsScene::itemForUuid(const QUuid& uuid) const
{
    QGraphicsItem* result = nullptr;
    for (auto* item : mItemsByUuid.values(uuid))
    {
        auto* graphics = item->mRegisteredGraphicsItem;
        if (graphics && graphics->scene() == this)
        {
            if (result && result != graphics)
                return nullptr;
            result = graphics;
        }
    }
    return result;
}

void UBCoreGraphicsScene::registerItemIdentity(QGraphicsItem* graphics)
{
    if (auto* item = dynamic_cast<UBItem*>(graphics))
    {
        if (item->mRegisteredScene)
            item->mRegisteredScene->unregisterItemIdentity(item);
        item->mRegisteredScene = this;
        item->mRegisteredGraphicsItem = graphics;
        mItemsByUuid.insert(item->uuid(), item);
    }
    for (auto* child : graphics->childItems())
        registerItemIdentity(child);
}

void UBCoreGraphicsScene::unregisterItemIdentity(UBItem* item)
{
    mItemsByUuid.remove(item->uuid(), item);
    item->mRegisteredScene.clear();
    item->mRegisteredGraphicsItem = nullptr;
}

void UBCoreGraphicsScene::unregisterItemTree(QGraphicsItem* graphics)
{
    if (auto* item = dynamic_cast<UBItem*>(graphics); item && item->mRegisteredScene == this)
        unregisterItemIdentity(item);
    for (auto* child : graphics->childItems())
        unregisterItemTree(child);
}
