/*
 * Copyright (C) 2015-2025 Département de l'Instruction Publique (DIP-SEM)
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


#include "UBDocumentToc.h"

#include <QUuid>

#include <algorithm>
#include <limits>

#include "document/UBTocSerializer.h"

static const QString UUID{"uuid"};
static const QString PAGE_ID{"id"};
static const QString ASSETS("assets");

UBDocumentToc::UBDocumentToc(const QString& documentPath)
    : mDocumentPath{documentPath}
{
}

UBDocumentToc::UBDocumentToc(const UBDocumentToc& other, const QString& documentPath)
    : mDocumentPath{documentPath}
    , mVersion{other.mVersion}
    , mToc{other.mToc}
    , mRevision{documentPath == other.mDocumentPath ? other.mRevision : QUuid::createUuid()}
    , mNextAvailablePageId{other.mNextAvailablePageId}
    , mModified{other.mModified || documentPath != other.mDocumentPath}
{
}

QVersionNumber UBDocumentToc::version() const
{
    return mVersion;
}

QUuid UBDocumentToc::revision() const
{
    return mRevision;
}

int UBDocumentToc::pageCount() const
{
    return mToc.count();
}

int UBDocumentToc::insert(int index)
{
    if (index >= 0 && index <= mToc.count())
    {
        int pageId = nextAvailablePageId();
        if (pageId < 0)
            return -1;
        mToc.insert(index, {{PAGE_ID, pageId}});
        markStructureChanged();
        return pageId;
    }

    return -1;
}

void UBDocumentToc::move(int fromIndex, int toIndex)
{
    if (isValidIndex(fromIndex) && isValidIndex(toIndex) && fromIndex != toIndex)
    {
        auto entry = mToc.at(fromIndex);
        mToc.removeAt(fromIndex);
        mToc.insert(toIndex, entry);
        markStructureChanged();
    }
}

void UBDocumentToc::remove(int index)
{
    if (isValidIndex(index))
    {
        mToc.remove(index);
        markStructureChanged();
    }
}

QUuid UBDocumentToc::uuid(int index) const
{
    if (isValidIndex(index))
    {
        return mToc.at(index).value(UUID).toUuid();
    }

    return {};
}

void UBDocumentToc::setUuid(int index, const QUuid& uuid)
{
    if (index < 0 || uuid.isNull())
    {
        return;
    }

    assureSize(index);
    if (this->uuid(index) == uuid)
        return;
    mToc[index][UUID] = uuid;
    markStructureChanged();
}

int UBDocumentToc::findUuid(const QUuid& sceneUuid) const
{
    if (sceneUuid.isNull())
        return -1;
    for (int i = 0; i < mToc.size(); ++i)
    {
        if (uuid(i) == sceneUuid)
        {
            return i;
        }
    }

    return -1;
}

int UBDocumentToc::pageId(int index) const
{
    if (isValidIndex(index))
    {
        return mToc.at(index).value(PAGE_ID).toInt();
    }

    return -1;
}

int UBDocumentToc::findPageId(int id) const
{
    if (id < 0)
        return -1;
    for (int index = 0; index < mToc.size(); ++index)
    {
        if (mToc.at(index).contains(PAGE_ID) && pageId(index) == id)
            return index;
    }
    return -1;
}

void UBDocumentToc::reservePageId(int pageId)
{
    if (pageId < 0 || pageId == std::numeric_limits<int>::max() || pageId < mNextAvailablePageId)
        return;
    mNextAvailablePageId = pageId + 1;
    mModified = true;
}

void UBDocumentToc::setPageId(int index, int pageId)
{
    if (index < 0 || pageId < 0 || pageId == std::numeric_limits<int>::max())
    {
        return;
    }

    assureSize(index);
    reservePageId(pageId);
    if (mToc[index].contains(PAGE_ID) && this->pageId(index) == pageId)
        return;
    mToc[index][PAGE_ID] = pageId;
    markStructureChanged();
}

QStringList UBDocumentToc::assets(int index) const
{
    if (isValidIndex(index))
    {
        return mToc.at(index).value(ASSETS).toStringList();
    }

    return {};
}

void UBDocumentToc::setAssets(int index, const QStringList& assets)
{
    if (index < 0)
    {
        return;
    }

    assureSize(index);
    if (hasAssetsEntry(index) && this->assets(index) == assets)
        return;
    mToc[index][ASSETS] = assets;
    mModified = true;
}

void UBDocumentToc::unsetAssets(int index)
{
    if (hasAssetsEntry(index))
    {
        mToc[index].remove(ASSETS);
        mModified = true;
    }
}

bool UBDocumentToc::hasAssetsEntry(int index) const
{
    return isValidIndex(index) && mToc.at(index).contains(ASSETS);
}

bool UBDocumentToc::load()
{
    UBTocJsonSerializer serializer(mDocumentPath);
    QUuid revision;
    if (!serializer.load(mVersion, mToc, revision, mNextAvailablePageId))
        return false;

    // Older writers do not preserve revision metadata. Start a new generation.
    mModified = revision.isNull();
    mRevision = revision.isNull() ? QUuid::createUuid() : revision;
    return true;
}

bool UBDocumentToc::save()
{
    if (mModified)
    {
        UBTocJsonSerializer serializer(mDocumentPath);
        if (!serializer.save(mVersion, mToc, mRevision, mNextAvailablePageId))
            return false;
        mModified = false;
    }
    return true;
}

void UBDocumentToc::restoreCheckpoint(const UBDocumentToc& checkpoint)
{
    Q_ASSERT(mDocumentPath == checkpoint.mDocumentPath);
    mVersion = checkpoint.mVersion;
    mToc = checkpoint.mToc;
    mRevision = checkpoint.mRevision;
    mNextAvailablePageId = checkpoint.mNextAvailablePageId;
    mModified = checkpoint.mModified;
}

int UBDocumentToc::nextAvailablePageId()
{
    if (mNextAvailablePageId == std::numeric_limits<int>::max())
        return -1;
    mModified = true;
    return mNextAvailablePageId++;
}

bool UBDocumentToc::isValidIndex(int index) const
{
    return index >= 0 && index < mToc.count();
}

void UBDocumentToc::assureSize(int index)
{
    if (index >= mToc.count())
    {
        mToc.resize(index + 1);
        markStructureChanged();
    }
}

void UBDocumentToc::markStructureChanged()
{
    mRevision = QUuid::createUuid();
    mModified = true;
}
