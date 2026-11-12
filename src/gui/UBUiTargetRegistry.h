/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard.
 *
 * OpenBoard is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 3 of the License, with a specific
 * linking exception for the OpenSSL project's "OpenSSL" library (or with
 * modified versions of it that use the same license as the "OpenSSL" library).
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
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QWidget>

class QTimer;

class UBUiTargetRegistry final : public QObject
{
    Q_OBJECT

public:
    explicit UBUiTargetRegistry(QObject* parent = nullptr);
    ~UBUiTargetRegistry() override;

    QString surfaceId() const;
    QWidget* surfaceWidget() const;
    QJsonObject surface() const;

    QJsonArray catalog() const;
    QJsonObject target(const QString& targetId) const;
    QStringList targetIds() const;

    void watch(const QStringList& targetIds);
    void unwatch();

    qint64 geometryRevision() const;

signals:
    void targetsChanged(const QStringList& targetIds);
    void surfaceChanged();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Target {
        QString id;
        QString kind;
        QStringList modes;
        bool boardOnly = false;
    };

    QWidget* resolveWidget(const QString& targetId) const;
    QJsonObject describe(const Target& target) const;
    void installFilters();
    void scheduleChange();
    void bumpGeometryRevision();

    QWidget* mSurface = nullptr;
    QHash<QString, Target> mTargets;
    QStringList mWatched;
    QList<QPointer<QWidget>> mFiltered;
    QTimer* mCoalesce = nullptr;
    qint64 mGeometryRevision = 1;
    bool mSurfaceDirty = false;
    bool mTargetsDirty = false;
};
