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
 * completions strokeCommitted and eraseCommitted.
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

    explicit UBAPIObjectObserver(const std::shared_ptr<UBGraphicsScene>& scene, QObject* parent = nullptr);
    static Snapshot capture(const UBGraphicsScene& scene);
    static QStringList objectTypes();
    // Readable keys and accepted changes per type, as reported by getCapabilities.
    static QJsonObject descriptors();
    // Whether the item lies in a native z layer where its siblings can be ordered.
    static bool isRestackable(const QGraphicsItem& item);
    const Snapshot& snapshot() const { return mSnapshot; }
    // Identities of the selected objects, as reported by selectionChanged.
    QJsonArray selection() const;
    void refresh(const UBNativeChange& change = {},
                 UBGraphicsScene::ContentGesture gesture = UBGraphicsScene::ContentGesture::None);

signals:
    void objectEvent(const QString& type, const QJsonObject& data, const UBNativeChange& change);

private:
    std::weak_ptr<UBGraphicsScene> mScene;
    Snapshot mSnapshot;
};
