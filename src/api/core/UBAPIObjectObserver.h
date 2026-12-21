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

#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QStringList>
#include <memory>

#include "domain/UBGraphicsScene.h"

/**
 * Tracks the content objects of one scene and derives events from snapshot diffs.
 *
 * A snapshot assigns every content item a stable identity (its UBItem uuid, or the
 * logical stroke uuid shared by its polygon fragments) and a JSON descriptor.
 * refresh() compares the new snapshot with the previous one and emits
 * objectCreated/objectChanged/objectRemoved, selectionChanged, and the gesture
 * completions strokeCommitted and eraseCommitted. A committed objectChanged has
 * the phase "end"; a direct user manipulation also reports its first change with
 * the phase "start", before it is committed. Playback is reported by
 * mediaStateChanged, never by objectChanged.
 */
class UBAPIObjectObserver final : public QObject
{
    Q_OBJECT

public:
    struct Snapshot
    {
        QMap<QString, QJsonObject> objects;
        QString error;
        // Object identities from the bottom of the native stacking order to the top.
        QStringList order;
    };

    // canUnlock: whether the host may unlock objects, which changes the operations a locked object offers.
    UBAPIObjectObserver(const std::shared_ptr<UBGraphicsScene>& scene, bool canUnlock, QObject* parent = nullptr);
    static Snapshot capture(const UBGraphicsScene& scene, bool canUnlock = false);
    static QStringList objectTypes();
    // Readable keys and accepted changes per type, as reported by getCapabilities.
    static QJsonObject descriptors(bool canUnlock = false);
    // Whether the item lies in a native z layer where its siblings can be ordered.
    static bool isRestackable(const QGraphicsItem& item);
    // Whether unlocking the item frees it: locked itself, not through a group, not the page
    // background, and with a native item delegate.
    static bool isUnlockable(const QGraphicsItem& item, const UBGraphicsScene& scene);
    const Snapshot& snapshot() const { return mSnapshot; }
    // Identities of the selected objects, as reported by selectionChanged.
    QJsonArray selection() const;
    void refresh(const UBNativeChange& change = {},
                 UBGraphicsScene::ContentGesture gesture = UBGraphicsScene::ContentGesture::None);

signals:
    void objectEvent(const QString& type, const QJsonObject& data, const UBNativeChange& change);

private:
    // Reports the objects an open user manipulation has started to change.
    void reportStart();

    std::weak_ptr<UBGraphicsScene> mScene;
    bool mCanUnlock = false;
    Snapshot mSnapshot;
    // Interaction reported with the phase "start", by object, until the manipulation is committed.
    QHash<QString, QString> mStarted;
    bool mStartQueued = false;
};
