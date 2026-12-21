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

#include "UBGraphicsScene.h"

#include <QThread>
#include <QTimer>

void UBGraphicsScene::beginContentChange(const UBNativeChange& change, ContentGesture gesture)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (mContentChangeDepth == 0)
    {
        flushContentChanges();
        mContentChange = change;
        mContentGesture = gesture;
    }
    else if (gesture != ContentGesture::None)
        mContentGesture = gesture;
    ++mContentChangeDepth;
}

void UBGraphicsScene::endContentChange()
{
    Q_ASSERT(QThread::currentThread() == thread());
    Q_ASSERT(mContentChangeDepth > 0);
    if (mContentChangeDepth <= 0)
        return;
    --mContentChangeDepth;
    // Native transforms and text edits do not necessarily add or remove items.
    mContentChangePending = true;
    flushContentChanges();
}

void UBGraphicsScene::notifyContentChange()
{
    mContentChangePending = true;
    if (mContentChangeDepth != 0 && mContentGesture == ContentGesture::Manipulation)
    {
        emit contentManipulated();
    }
    if (mContentChangeDepth != 0 || mContentChangeQueued)
        return;
    mContentChangeQueued = true;
    QTimer::singleShot(0, this, [this]
    {
        mContentChangeQueued = false;
        flushContentChanges();
    });
}

void UBGraphicsScene::flushContentChanges()
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!mContentChangePending || mContentChangeDepth != 0)
        return;
    const auto change = mContentChange;
    const auto gesture = mContentGesture;
    mContentChangePending = false;
    mContentChange = {};
    mContentGesture = ContentGesture::None;
    emit contentCommitted(change, gesture);
}
