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

#include "gui/UBUiTargetRegistry.h"

#include "board/UBBoardController.h"
#include "board/UBBoardPaletteManager.h"
#include "board/UBBoardView.h"
#include "core/UBApplication.h"
#include "core/UBApplicationController.h"
#include "gui/UBActionPalette.h"
#include "gui/UBBackgroundPalette.h"
#include "gui/UBMainWindow.h"
#include "gui/UBStylusPalette.h"

#include <QAction>
#include <QEvent>
#include <QTimer>
#include <QToolBar>

UBUiTargetRegistry::UBUiTargetRegistry(QObject* parent) : QObject(parent), mSurface(UBApplication::mainWindow)
{
    mCoalesce = new QTimer(this);
    mCoalesce->setSingleShot(true);
    mCoalesce->setInterval(0);
    connect(mCoalesce, &QTimer::timeout, this, [this] {
        installFilters();
        const bool surfaceDirty = mSurfaceDirty;
        const bool targetsDirty = mTargetsDirty;
        mSurfaceDirty = false;
        mTargetsDirty = false;
        if (!surfaceDirty && !targetsDirty)
            return;
        bumpGeometryRevision();
        if (surfaceDirty)
            emit surfaceChanged();
        emit targetsChanged(mWatched.isEmpty() ? targetIds() : mWatched);
    });

    auto add = [this](const QString& id, const QString& kind, bool boardOnly) {
        Target target;
        target.id = id;
        target.kind = kind;
        target.modes = QStringList{QStringLiteral("board")};
        target.boardOnly = boardOnly;
        mTargets.insert(id, target);
    };
    for (const QString& id : {QStringLiteral("tool.pen"), QStringLiteral("tool.marker"), QStringLiteral("tool.eraser"),
                              QStringLiteral("tool.selector"), QStringLiteral("tool.interact"), QStringLiteral("tool.line"),
                              QStringLiteral("toolbar.background"), QStringLiteral("palette.background"),
                              QStringLiteral("board.viewport")})
        add(id, QStringLiteral("widget"), true);

    installFilters();
}

UBUiTargetRegistry::~UBUiTargetRegistry()
{
    for (const auto& widget : mFiltered)
        if (widget)
            widget->removeEventFilter(this);
}

QString UBUiTargetRegistry::surfaceId() const
{
    return QStringLiteral("mainWindow");
}

QWidget* UBUiTargetRegistry::surfaceWidget() const
{
    return mSurface;
}

QJsonObject UBUiTargetRegistry::surface() const
{
    QWidget* widget = surfaceWidget();
    QJsonObject value{{QStringLiteral("surfaceId"), surfaceId()},
                      {QStringLiteral("geometryRevision"), static_cast<double>(mGeometryRevision)},
                      {QStringLiteral("available"), widget && widget->isVisible()}};
    if (widget) {
        value.insert(QStringLiteral("width"), widget->width());
        value.insert(QStringLiteral("height"), widget->height());
    }
    return value;
}

QJsonArray UBUiTargetRegistry::catalog() const
{
    QJsonArray targets;
    for (auto it = mTargets.constBegin(); it != mTargets.constEnd(); ++it) {
        QJsonArray modes;
        for (const QString& mode : it.value().modes)
            modes.append(mode);
        targets.append(QJsonObject{{QStringLiteral("targetId"), it.value().id},
                                   {QStringLiteral("kind"), it.value().kind},
                                   {QStringLiteral("modes"), modes}});
    }
    return targets;
}

QJsonObject UBUiTargetRegistry::target(const QString& targetId) const
{
    const auto it = mTargets.constFind(targetId);
    if (it == mTargets.constEnd())
        return {};
    return describe(it.value());
}

QStringList UBUiTargetRegistry::targetIds() const
{
    QStringList ids = mTargets.keys();
    ids.sort();
    return ids;
}

void UBUiTargetRegistry::watch(const QStringList& targetIds)
{
    mWatched = targetIds;
}

void UBUiTargetRegistry::unwatch()
{
    mWatched.clear();
}

qint64 UBUiTargetRegistry::geometryRevision() const
{
    return mGeometryRevision;
}

bool UBUiTargetRegistry::eventFilter(QObject* watched, QEvent* event)
{
    Q_UNUSED(watched);
    switch (event->type()) {
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::Show:
    case QEvent::Hide:
    case QEvent::LayoutRequest:
    case QEvent::ParentChange:
    case QEvent::Destroy:
    case QEvent::EnabledChange:
        mSurfaceDirty = true;
        mTargetsDirty = true;
        if (!mCoalesce->isActive())
            mCoalesce->start();
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}

QWidget* UBUiTargetRegistry::resolveWidget(const QString& targetId) const
{
    auto* board = UBApplication::boardController;
    auto* window = UBApplication::mainWindow;
    if (!board || !window)
        return nullptr;
    if (targetId == QStringLiteral("board.viewport"))
        return board->controlView();
    if (targetId == QStringLiteral("toolbar.background"))
        return window->boardToolBar->widgetForAction(window->actionBackgrounds);
    if (targetId == QStringLiteral("palette.background"))
        return window->findChild<UBBackgroundPalette*>();
    if (targetId.startsWith(QStringLiteral("tool."))) {
        auto* palette = board->paletteManager() ? board->paletteManager()->stylusPalette() : nullptr;
        if (!palette)
            return nullptr;
        const QHash<QString, QAction*> actions{{QStringLiteral("tool.pen"), window->actionPen},
                                               {QStringLiteral("tool.marker"), window->actionMarker},
                                               {QStringLiteral("tool.eraser"), window->actionEraser},
                                               {QStringLiteral("tool.selector"), window->actionSelector},
                                               {QStringLiteral("tool.interact"), window->actionPlay},
                                               {QStringLiteral("tool.line"), window->actionLine}};
        QAction* action = actions.value(targetId);
        return action ? palette->getButtonFromAction(action) : nullptr;
    }
    return nullptr;
}

QJsonObject UBUiTargetRegistry::describe(const Target& target) const
{
    QJsonObject descriptor{{QStringLiteral("targetId"), target.id},
                           {QStringLiteral("surfaceId"), surfaceId()},
                           {QStringLiteral("kind"), target.kind},
                           {QStringLiteral("geometryRevision"), static_cast<double>(mGeometryRevision)},
                           {QStringLiteral("available"), false},
                           {QStringLiteral("visible"), false},
                           {QStringLiteral("enabled"), false}};

    QWidget* surface = surfaceWidget();
    QWidget* widget = resolveWidget(target.id);
    QString reason;
    if (!surface || !surface->isVisible())
        reason = QStringLiteral("surfaceUnavailable");
    else if (target.boardOnly && UBApplication::applicationController && UBApplication::applicationController->isShowingDesktop())
        reason = QStringLiteral("wrongMode");
    else if (!widget)
        reason = QStringLiteral("unavailable");
    else if (!widget->isVisible())
        reason = QStringLiteral("hidden");
    else if (!widget->isEnabled())
        reason = QStringLiteral("disabled");

    const bool available = reason.isEmpty();
    descriptor.insert(QStringLiteral("available"), available);
    descriptor.insert(QStringLiteral("visible"), widget && widget->isVisible());
    descriptor.insert(QStringLiteral("enabled"), widget && widget->isEnabled());
    if (!available) {
        descriptor.insert(QStringLiteral("reason"), reason);
        descriptor.insert(QStringLiteral("rect"), QJsonValue::Null);
        return descriptor;
    }

    const QPoint topLeft = surface->mapFromGlobal(widget->mapToGlobal(QPoint(0, 0)));
    descriptor.insert(QStringLiteral("rect"), QJsonObject{{QStringLiteral("x"), topLeft.x()},
                                                          {QStringLiteral("y"), topLeft.y()},
                                                          {QStringLiteral("width"), widget->width()},
                                                          {QStringLiteral("height"), widget->height()}});
    return descriptor;
}

void UBUiTargetRegistry::installFilters()
{
    QList<QWidget*> widgets{surfaceWidget()};
    for (const QString& id : mTargets.keys())
        widgets.append(resolveWidget(id));
    for (auto* widget : widgets) {
        if (!widget)
            continue;
        bool installed = false;
        for (const auto& filtered : mFiltered) {
            if (filtered == widget) {
                installed = true;
                break;
            }
        }
        if (installed)
            continue;
        widget->installEventFilter(this);
        mFiltered.append(widget);
    }
}

void UBUiTargetRegistry::scheduleChange()
{
    mSurfaceDirty = true;
    mTargetsDirty = true;
    if (!mCoalesce->isActive())
        mCoalesce->start();
}

void UBUiTargetRegistry::bumpGeometryRevision()
{
    ++mGeometryRevision;
}