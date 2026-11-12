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

#include <functional>

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegion>
#include <QStringList>

#include "api/core/UBAPIRequestDispatcher.h"

class UBUiTargetRegistry;

/**
 * Transport for the internal guidance host.
 *
 * It exposes the semantic UI target catalog, target observation and the
 * overlay layout feedback on a dedicated bridge, plus the learner's
 * progress. It is not a pedagogical controller: steps and validation are
 * still decided by the presentation.
 */
class UBTutorialAPI final : public UBAPIRequestDispatcher
{
    Q_OBJECT

public:
    explicit UBTutorialAPI(UBUiTargetRegistry* registry, QObject* parent = nullptr);

    using LayoutSink = std::function<bool(const QRegion&)>;
    void setLayoutSink(LayoutSink sink);

signals:
    void eventPublished(const QJsonObject& event);
    void closeRequested();

private:
    void registerCommands();
    void updateWatchedTargets();
    QJsonObject capabilities() const;
    QJsonObject descriptor(const QString& targetId) const;
    QJsonArray descriptions(const QStringList& targetIds) const;
    QJsonObject publish(const QString& type, const QJsonObject& data);
    static QString progressKey(const QString& tutorialId);

    UBUiTargetRegistry* mRegistry = nullptr;
    LayoutSink mLayoutSink;
    QHash<QString, QStringList> mSubscriptions;
    quint64 mSequence = 0;
    qint64 mLayoutRevision = 0;
};