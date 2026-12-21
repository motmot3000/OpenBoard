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

#include "api/openboard/UBOpenBoardAPI.h"
#include "api/core/UBAPIValue.h"
#include "api/core/UBAPIWorkScope.h"
#include "board/UBBoardController.h"
#include "board/UBBoardPaletteManager.h"
#include "board/UBBoardView.h"
#include "core/UB.h"
#include "core/UBApplication.h"
#include "core/UBApplicationController.h"
#include "core/UBSettings.h"
#include "domain/UBGraphicsScene.h"
#include "domain/UBSceneContentChange.h"
#include "gui/UBBackgroundManager.h"
#include "gui/UBDockPalette.h"
#include "gui/UBLeftPalette.h"
#include "gui/UBRightPalette.h"

#include <QLocale>
#include <QPointer>
#include <QScrollBar>
#include <utility>

namespace
{
    constexpr qreal PenMarkerMinWidth = 0.5;
    constexpr qreal PenMarkerMaxWidth = 50.0;
    constexpr qreal EraserMinWidth = 1.0;
    constexpr qreal EraserMaxWidth = 256.0;

    bool parseToolColor(const QJsonValue& value, QColor& onLight, QColor& onDark)
    {
        onLight = QColor();
        onDark = QColor();
        if (!value.isObject())
        {
            return false;
        }
        const QJsonObject obj = value.toObject();
        const bool hasFlat = obj.contains("rgb") || obj.contains("opacity");
        const bool hasThemed = obj.contains("onLight") || obj.contains("onDark");
        if (hasFlat == hasThemed)
        {
            return false;
        }
        if (hasFlat)
        {
            const QColor parsed = UBAPIValue::color(value);
            if (!parsed.isValid())
            {
                return false;
            }
            onLight = parsed;
            onDark = parsed;
            return true;
        }
        if (obj.contains("onLight"))
        {
            onLight = UBAPIValue::color(obj.value("onLight"));
            if (!onLight.isValid())
            {
                return false;
            }
        }
        if (obj.contains("onDark"))
        {
            onDark = UBAPIValue::color(obj.value("onDark"));
            if (!onDark.isValid())
            {
                return false;
            }
        }
        return onLight.isValid() || onDark.isValid();
    }
}

QJsonObject UBOpenBoardAPI::viewState() const
{
    auto* board = UBApplication::boardController;
    auto* view = board->controlView();
    const QPointF center = view->mapToScene(view->viewport()->rect().center());
    const QRectF visible = view->mapToScene(view->viewport()->rect()).boundingRect();
    // "scale" is the exact scene-to-view factor in logical pixels per scene
    // unit, which lets a caller place an overlay precisely on a scene item
    // using the center and the item bounds returned by getObjects.
    return {{"zoom", board->currentZoom()}, {"scale", view->transform().m11()},
            {"center", QJsonObject{{"x", center.x()}, {"y", center.y()}}},
            {"visibleBounds", QJsonObject{{"x", visible.x()}, {"y", visible.y()},
                                          {"width", visible.width()}, {"height", visible.height()}}}};
}

QJsonObject UBOpenBoardAPI::panelState() const
{
    auto* manager = UBApplication::boardController ? UBApplication::boardController->paletteManager() : nullptr;
    QJsonObject result;
    for (const QString& id : {QString("left"), QString("right")})
    {
        UBDockPalette* panel = !manager ? nullptr
            : (id == "left" ? static_cast<UBDockPalette*>(manager->leftPalette()) : manager->rightPalette());
        result.insert(id, QJsonObject{
            {"visible", panel && panel->isVisible() && panel->isExpanded()},
            {"available", panel && panel->isVisible()},
            {"activeTab", panel ? panel->activeTab() : QString()},
            {"tabs", panel ? QJsonArray::fromStringList(panel->tabs()) : QJsonArray{}}
        });
    }
    return result;
}

QJsonObject UBOpenBoardAPI::panelTabs() const
{
    QJsonObject result{{"left", QJsonArray{}}, {"right", QJsonArray{}}};
    auto* manager = UBApplication::boardController ? UBApplication::boardController->paletteManager() : nullptr;
    if (!manager)
    {
        return result;
    }
    if (auto* left = manager->leftPalette())
    {
        result.insert("left", QJsonArray::fromStringList(left->registeredTabs()));
    }
    if (auto* right = manager->rightPalette())
    {
        result.insert("right", QJsonArray::fromStringList(right->registeredTabs()));
    }
    return result;
}

QJsonObject UBOpenBoardAPI::backgroundState() const
{
    const auto scene = UBApplication::boardController->activeScene();
    if (!scene)
    {
        return {};
    }
    const auto* ruling = scene->background();
    const QString type = (ruling && ruling->isCrossed()) ? "crossed"
                       : (ruling && ruling->isRuled()) ? "ruled" : "plain";
    return {{"dark", scene->isDarkBackground()},
            {"ruling", ruling ? ruling->uuid().toString(QUuid::WithoutBraces) : "none"},
            {"type", type},
            {"intermediateLines", ruling && ruling->hasIntermediateLines()},
            {"crossed", ruling && ruling->isCrossed()},
            {"ruled", ruling && ruling->isRuled()},
            {"gridSize", scene->backgroundGridSize()}};
}

QJsonArray UBOpenBoardAPI::backgroundCatalog() const
{
    // "none" is a page without ruling; the native palette does not list it, so it has no name.
    QJsonArray catalog{QJsonObject{{"id", "none"}, {"name", QJsonValue::Null}, {"type", "plain"},
                                   {"intermediateLines", false}, {"custom", false}}};
    auto* manager = UBApplication::boardController ? UBApplication::boardController->backgroundManager() : nullptr;
    if (!manager)
    {
        return catalog;
    }

    // Same order and names as the native background palette.
    const QString language = QLocale().name().left(2);
    for (const auto* ruling : manager->backgrounds())
    {
        const QString type = ruling->isCrossed() ? "crossed" : ruling->isRuled() ? "ruled" : "plain";
        catalog.append(QJsonObject{{"id", ruling->uuid().toString(QUuid::WithoutBraces)},
                                   {"name", ruling->description(language)}, {"type", type},
                                   {"intermediateLines", ruling->hasIntermediateLines()},
                                   {"custom", ruling->isUserProvided()}});
    }
    return catalog;
}

QJsonObject UBOpenBoardAPI::backgroundProperties() const
{
    using namespace UBAPIValue;
    QJsonArray rulings{"none"};
    auto* manager = UBApplication::boardController ? UBApplication::boardController->backgroundManager() : nullptr;
    if (manager)
    {
        for (const auto* ruling : manager->backgrounds())
        {
            rulings.append(ruling->uuid().toString(QUuid::WithoutBraces));
        }
    }
    return {{"dark", boolean()},
            {"ruling", QJsonObject{{"type", "string"}, {"enum", rulings}}},
            {"type", enumeration({"plain", "ruled", "crossed"})},
            {"intermediateLines", boolean()},
            {"gridSize", QJsonObject{{"type", "integer"},
                                     {"minimum", UBSettings::minCrossSize},
                                     {"maximum", UBSettings::maxCrossSize}}}};
}

std::optional<UBOpenBoardAPI::BackgroundRequest> UBOpenBoardAPI::backgroundRequest(const QString& requestId,
                                                                                   const QJsonObject& args)
{
    const bool hasRuling = args.contains("ruling");
    const bool hasType = args.contains("type");
    if (!args.contains("dark") && !hasRuling && !hasType && !args.contains("gridSize"))
    {
        fail(requestId, "INVALID_ARGUMENT", "Supply at least one background property to change.");
        return std::nullopt;
    }
    if (hasRuling && hasType)
    {
        fail(requestId, "INVALID_ARGUMENT", "Cannot specify both ruling and type.");
        return std::nullopt;
    }
    if (args.contains("intermediateLines") && !hasType)
    {
        fail(requestId, "INVALID_ARGUMENT", "intermediateLines requires type.");
        return std::nullopt;
    }

    BackgroundRequest request;
    auto* manager = UBApplication::boardController ? UBApplication::boardController->backgroundManager() : nullptr;
    if (hasRuling)
    {
        const QString rulingId = args.value("ruling").toString();
        const UBBackgroundRuling* ruling = nullptr;
        if (rulingId != "none")
        {
            ruling = manager ? manager->background(QUuid(rulingId)) : nullptr;
            if (!ruling)
            {
                fail(requestId, "NOT_FOUND", "The requested background ruling is unavailable.");
                return std::nullopt;
            }
        }
        request.ruling = ruling;
    }
    if (hasType)
    {
        const QString type = args.value("type").toString();
        const bool crossed = type == "crossed";
        const bool ruled = type == "ruled";
        const bool intermediate = args.value("intermediateLines").toBool(false);
        const UBBackgroundRuling* ruling = manager ? manager->guessBackground(crossed, ruled, intermediate) : nullptr;
        if (!ruling && (crossed || ruled || intermediate))
        {
            fail(requestId, "NOT_FOUND", "No matching background ruling is available.");
            return std::nullopt;
        }
        request.ruling = ruling;
    }
    if (args.contains("dark"))
    {
        request.dark = args.value("dark").toBool();
    }
    if (args.contains("gridSize"))
    {
        request.gridSize = args.value("gridSize").toInt();
    }
    return request;
}

QJsonObject UBOpenBoardAPI::toolCapabilities() const
{
    auto* s = UBSettings::settings();
    const QJsonArray persistence = UBAPIProfiles::Internal.testFlag(hostProfile())
        ? QJsonArray{"session", "user"}
        : QJsonArray{"session"};
    const QJsonArray colorThemes{"onLight", "onDark"};
    const QJsonObject inkWidthRange{{"min", PenMarkerMinWidth}, {"max", PenMarkerMaxWidth}};
    const QJsonObject eraserWidthRange{{"min", EraserMinWidth}, {"max", EraserMaxWidth}};
    return {{"pen", QJsonObject{{"color", true},
                                {"colorThemes", colorThemes},
                                {"widthPresets", QJsonArray{s->boardPenFineWidth->get().toDouble(),
                                                            s->boardPenMediumWidth->get().toDouble(),
                                                            s->boardPenStrongWidth->get().toDouble()}},
                                {"widthRange", inkWidthRange},
                                {"opacity", false},
                                {"persistence", persistence}}},
            {"marker", QJsonObject{{"color", true},
                                   {"colorThemes", colorThemes},
                                   {"widthPresets", QJsonArray{s->boardMarkerFineWidth->get().toDouble(),
                                                               s->boardMarkerMediumWidth->get().toDouble(),
                                                               s->boardMarkerStrongWidth->get().toDouble()}},
                                   {"widthRange", inkWidthRange},
                                   {"opacity", true},
                                   {"persistence", persistence}}},
            {"eraser", QJsonObject{{"color", false},
                                   {"widthPresets", QJsonArray{s->eraserFineWidth(),
                                                               s->eraserMediumWidth(),
                                                               s->eraserStrongWidth()}},
                                   {"widthRange", eraserWidthRange},
                                   {"opacity", false},
                                   {"persistence", persistence}}}};
}

void UBOpenBoardAPI::registerUICommands()
{
    using namespace UBAPIValue;
    auto* preferences = UBSettings::settings();
    if (UBAPIProfiles::Internal.testFlag(hostProfile()))
    {
        QPointer<QObject> owner(this);
        mScope->onCleanup([owner, setting = QPointer<UBSetting>(preferences->appToolBarPositionedAtTop)]
        {
            UBNativeChangeScope origin(UBNativeChange::system(UBNativeChange::Cause::Reset));
            if (setting && owner)
            {
                setting->clearTemporary(owner);
            }
        });
    }
    if (UBAPIProfiles::Board.testFlag(hostProfile()))
    {
        QPointer<QObject> owner(this);
        mScope->onCleanup([owner, preferences = QPointer<UBSettings>(preferences)]
        {
            UBNativeChangeScope origin(UBNativeChange::system(UBNativeChange::Cause::Reset));
            if (preferences && owner)
            {
                preferences->clearTemporaryToolSettings(owner);
            }
        });
    }
    registerCommand("setSettings", objectSchema({{"changes", objectSchema({{"toolbarPosition", enumeration({"top", "bottom"})}}, {"toolbarPosition"})},
        {"persistence", enumeration({"session", "user"})}}, {"changes", "persistence"}),
        [this, preferences](const QString& id, const QJsonObject& args) {
        if (!mScope->isValid()) { fail(id, "CONTEXT_CHANGED", "The work scope is closed."); return; }
        UBNativeChangeScope origin(UBNativeChange::api(id));
        QPointer<UBOpenBoardAPI> guard(this);
        auto* setting = preferences->appToolBarPositionedAtTop;
        const bool top = args.value("changes").toObject().value("toolbarPosition") == "top";
        if (args.value("persistence") == "session") setting->setTemporary(this, top);
        else {
            setting->set(top);
            if (!guard) return;
            if (!preferences->sync()) { fail(id, "IO_ERROR", "The user settings could not be saved."); return; }
        }
        if (guard && !isClosed()) finish(id, settings());
    }, UBAPIProfiles::Internal);

    const QJsonObject toolColorSchema = objectSchema({
        {"rgb", string()},
        {"opacity", QJsonObject{{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
        {"onLight", colorSchema()},
        {"onDark", colorSchema()}
    });
    registerCommand("setToolSettings", objectSchema({
        {"tool", enumeration({"pen", "marker", "eraser"})},
        {"settings", objectSchema({{"color", toolColorSchema},
                                   {"presetIndex", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 2}}},
                                   {"width", number()},
                                   {"opacity", QJsonObject{{"type", "number"}, {"minimum", 0}, {"maximum", 1}}}})},
        {"persistence", enumeration({"session", "user"})}
    }, {"tool", "settings"}), [this, preferences](const QString& id, const QJsonObject& args)
    {
        const auto changes = args.value("settings").toObject();
        const QString tool = args.value("tool").toString();
        const QString persistence = args.value("persistence").toString("session");
        if (changes.isEmpty())
        {
            fail(id, "INVALID_ARGUMENT", "Supply valid tool settings.");
            return;
        }
        if (changes.contains("presetIndex") && changes.contains("width"))
        {
            fail(id, "INVALID_ARGUMENT", "Cannot specify both presetIndex and width.");
            return;
        }
        if (tool == "eraser" && changes.contains("color"))
        {
            fail(id, "UNSUPPORTED", "The eraser has no color setting.");
            return;
        }
        if (tool != "marker" && changes.contains("opacity"))
        {
            fail(id, "UNSUPPORTED", "Only the marker has an opacity setting.");
            return;
        }
        QColor onLight;
        QColor onDark;
        if (changes.contains("color") && !parseToolColor(changes.value("color"), onLight, onDark))
        {
            fail(id, "INVALID_ARGUMENT", "Supply valid tool colors.");
            return;
        }
        if (changes.contains("width"))
        {
            const qreal width = changes.value("width").toDouble();
            const qreal minWidth = tool == "eraser" ? EraserMinWidth : PenMarkerMinWidth;
            const qreal maxWidth = tool == "eraser" ? EraserMaxWidth : PenMarkerMaxWidth;
            if (width < minWidth || width > maxWidth)
            {
                fail(id, "INVALID_ARGUMENT", "The tool width is outside the supported range.");
                return;
            }
        }
        const bool durable = persistence == "user";
        if (durable && !UBAPIProfiles::Internal.testFlag(hostProfile()))
        {
            fail(id, "PERMISSION_DENIED", "Persistent tool settings are restricted to internal hosts.",
                 {{"hostProfile", UBAPIProfiles::name(hostProfile())}});
            return;
        }
        if (durable && changes.contains("width"))
        {
            fail(id, "UNSUPPORTED", "Custom tool widths are only supported with session persistence.");
            return;
        }
        const auto target = context();
        if (!requireScene(id, target.value("documentId").toString(), target.value("pageId").toString(), true))
        {
            return;
        }
        UBNativeChangeScope origin(UBNativeChange::api(id));
        QPointer<UBOpenBoardAPI> guard(this);
        if (changes.contains("presetIndex"))
        {
            const int index = changes.value("presetIndex").toInt();
            if (durable)
            {
                if (tool == "pen")
                {
                    preferences->setPenWidthIndex(index);
                }
                else if (tool == "marker")
                {
                    preferences->setMarkerWidthIndex(index);
                }
                else
                {
                    preferences->setEraserWidthIndex(index);
                }
            }
            else
            {
                if (tool == "pen")
                {
                    preferences->setTemporaryPenWidthIndex(this, index);
                }
                else if (tool == "marker")
                {
                    preferences->setTemporaryMarkerWidthIndex(this, index);
                }
                else
                {
                    preferences->setTemporaryEraserWidthIndex(this, index);
                }
            }
        }
        else if (changes.contains("width"))
        {
            const qreal width = changes.value("width").toDouble();
            if (tool == "pen")
            {
                preferences->setTemporaryPenWidth(this, width);
            }
            else if (tool == "marker")
            {
                preferences->setTemporaryMarkerWidth(this, width);
            }
            else
            {
                preferences->setTemporaryEraserWidth(this, width);
            }
        }
        if (!guard || isClosed())
        {
            return;
        }
        if (changes.contains("color"))
        {
            if (durable)
            {
                preferences->setUserToolColor(tool == "marker", onLight, onDark);
            }
            else
            {
                preferences->setTemporaryToolColor(this, tool == "marker", onLight, onDark);
            }
        }
        if (!guard || isClosed())
        {
            return;
        }
        if (changes.contains("opacity"))
        {
            const qreal alpha = changes.value("opacity").toDouble();
            if (durable)
            {
                preferences->setUserMarkerAlpha(alpha);
            }
            else
            {
                preferences->setTemporaryMarkerAlpha(this, alpha);
            }
        }
        if (!guard || isClosed())
        {
            return;
        }
        if (durable && !preferences->sync())
        {
            fail(id, "IO_ERROR", "The user settings could not be saved.");
            return;
        }
        if (guard && !isClosed())
        {
            finish(id, state().value("toolSettings").toObject().value(tool));
        }
    }, UBAPIProfiles::Board);

    QJsonObject backgroundTarget = backgroundProperties();
    backgroundTarget.insert("documentId", string());
    backgroundTarget.insert("pageId", string());
    registerCommand("setBackground", objectSchema(backgroundTarget, {"documentId", "pageId"}),
                    [this](const QString& id, const QJsonObject& args)
    {
        const auto request = backgroundRequest(id, args);
        if (!request)
        {
            return;
        }
        auto scene = requireScene(id, args.value("documentId").toString(), args.value("pageId").toString(), true);
        if (!scene)
        {
            return;
        }
        auto* board = UBApplication::boardController;
        const UBBackgroundRuling* ruling = request->ruling.value_or(scene->background());
        const bool dark = request->dark.value_or(scene->isDarkBackground());
        const int gridSize = request->gridSize.value_or(scene->backgroundGridSize());
        const bool changed = dark != scene->isDarkBackground()
            || ruling != scene->background()
            || gridSize != scene->backgroundGridSize();
        UBNativeChangeScope origin(UBNativeChange::api(id));
        QPointer<UBOpenBoardAPI> guard(this);
        {
            UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
            if (request->gridSize)
            {
                scene->setBackgroundGridSize(gridSize);
            }
            if (changed)
            {
                scene->setModified(true);
            }
            board->setBackground(dark, ruling);
        }
        if (guard && !isClosed())
        {
            finish(id, backgroundState());
        }
    }, UBAPIProfiles::Board);

    registerCommand("setView", objectSchema({
        {"documentId", string()},
        {"pageId", string()},
        {"zoom", QJsonObject{{"type", "number"}, {"minimum", 0.1}, {"maximum", 20}}},
        {"center", objectSchema({{"x", coordinate()}, {"y", coordinate()}}, {"x", "y"})},
        {"fit", enumeration({"page", "content"})}
    }, {"documentId", "pageId"}), [this](const QString& id, const QJsonObject& args)
    {
        const bool hasFit = args.contains("fit");
        const bool hasZoom = args.contains("zoom");
        const bool hasCenter = args.contains("center");
        if (hasFit && (hasZoom || hasCenter))
        {
            fail(id, "INVALID_ARGUMENT", "Cannot combine fit with zoom or center.");
            return;
        }
        if (!hasFit && (!hasZoom || !hasCenter))
        {
            fail(id, "INVALID_ARGUMENT", "Supply either fit or both zoom and center.");
            return;
        }
        const auto scene = requireScene(id, args.value("documentId").toString(), args.value("pageId").toString(), true);
        if (!scene)
        {
            return;
        }
        auto* board = UBApplication::boardController;
        auto* view = board->controlView();
        UBNativeChangeScope origin(UBNativeChange::api(id));
        QPointer<UBOpenBoardAPI> guard(this);
        const auto applyZoomAndCenter = [board, view, &guard, this](qreal targetZoom, const QPointF& point)
        {
            board->zoom(targetZoom / board->currentZoom(), point);
            if (!guard || isClosed())
            {
                return false;
            }
            board->centerOn(point);
            // centerOn only replaces the transform: scroll bars moved meanwhile
            // (an item brought into view, for instance) would leave the point
            // off-centre. The remaining offset is translated away.
            const QPointF reached = view->mapToScene(view->viewport()->rect().center());
            view->translate(reached.x() - point.x(), reached.y() - point.y());
            board->persistViewPositionOnCurrentScene();
            if (UBApplication::applicationController)
            {
                UBApplication::applicationController->adjustDisplayView();
            }
            emit board->controlViewportChanged();
            return true;
        };
        if (hasFit)
        {
            const QString fit = args.value("fit").toString();
            if (fit == "page")
            {
                board->zoomRestore();
            }
            else
            {
                const QRectF content = scene->annotationsBoundingRect();
                const QRect viewport = view->viewport()->rect();
                const qreal systemScale = board->systemScaleFactor();
                if (content.isNull() || (content.width() <= 0.0 && content.height() <= 0.0)
                    || viewport.width() <= 0 || viewport.height() <= 0 || systemScale <= 0.0)
                {
                    board->zoomRestore();
                }
                else
                {
                    constexpr qreal fitFillRatio = 0.9; // 5% margin on each side.
                    const qreal availWidth = viewport.width() * fitFillRatio;
                    const qreal availHeight = viewport.height() * fitFillRatio;
                    qreal targetScale = systemScale * UB_MAX_ZOOM;
                    if (content.width() > 0.0)
                    {
                        targetScale = qMin(targetScale, availWidth / content.width());
                    }
                    if (content.height() > 0.0)
                    {
                        targetScale = qMin(targetScale, availHeight / content.height());
                    }
                    const qreal targetZoom = qBound(0.1, targetScale / systemScale, static_cast<qreal>(UB_MAX_ZOOM));
                    if (!applyZoomAndCenter(targetZoom, content.center()))
                    {
                        return;
                    }
                }
            }
        }
        else
        {
            const auto center = args.value("center").toObject();
            const QPointF point(center.value("x").toDouble(), center.value("y").toDouble());
            if (!applyZoomAndCenter(args.value("zoom").toDouble(), point))
            {
                return;
            }
        }
        if (guard && !isClosed())
        {
            finish(id, viewState());
        }
    }, UBAPIProfiles::Board);
    registerCommand("setMode", objectSchema({{"mode", enumeration({"board", "documents", "desktop", "web"})}}, {"mode"}),
        [this](const QString& id, const QJsonObject& args) {
        if (!mScope->isValid()) { fail(id, "CONTEXT_CHANGED", "The work scope is closed."); return; }
        const QString mode = args.value("mode").toString();
        UBNativeChangeScope origin(UBNativeChange::api(id));
        QPointer<UBOpenBoardAPI> guard(this);
        auto* app = UBApplication::applicationController;
        if (mode == "board") app->showBoard();
        else if (mode == "documents") app->showDocument();
        else if (mode == "desktop") app->showDesktop(true);
        else app->showInternet();
        if (!guard || isClosed()) return;
        if (modeName() != mode) fail(id, "UNAVAILABLE", "The requested mode is unavailable.");
        else finish(id, QJsonObject{{"mode", modeName()}});
    }, UBAPIProfiles::Internal);
    registerCommand("setPanel", objectSchema({
        {"panelId", enumeration({"left", "right"})},
        {"visible", boolean()},
        {"tab", string()}
    }, {"panelId"}), [this](const QString& id, const QJsonObject& args)
    {
        if (!mScope->isValid())
        {
            fail(id, "CONTEXT_CHANGED", "The work scope is closed.");
            return;
        }
        const bool hasVisible = args.contains("visible");
        const bool hasTab = args.contains("tab");
        if (!hasVisible && !hasTab)
        {
            fail(id, "INVALID_ARGUMENT", "Supply visible, tab, or both.");
            return;
        }
        auto* manager = UBApplication::boardController ? UBApplication::boardController->paletteManager() : nullptr;
        const QString panelId = args.value("panelId").toString();
        UBDockPalette* panel = !manager ? nullptr
            : (panelId == "left" ? static_cast<UBDockPalette*>(manager->leftPalette()) : manager->rightPalette());
        if (!panel || !panel->isVisible())
        {
            fail(id, "UNAVAILABLE", "The panel is unavailable in the current mode.");
            return;
        }
        const QString tab = args.value("tab").toString();
        if (hasTab)
        {
            if (tab.isEmpty() || !panel->registeredTabs().contains(tab))
            {
                fail(id, "INVALID_ARGUMENT", "Unknown panel tab.");
                return;
            }
            if (!panel->tabs().contains(tab))
            {
                fail(id, "UNAVAILABLE", "The requested panel tab is not currently available.");
                return;
            }
        }
        UBNativeChangeScope origin(UBNativeChange::api(id));
        QPointer<UBOpenBoardAPI> guard(this);
        if (hasTab && !panel->setActiveTab(tab))
        {
            fail(id, "UNAVAILABLE", "The requested panel tab could not be activated.");
            return;
        }
        if (!guard || isClosed())
        {
            return;
        }
        if (hasVisible)
        {
            panel->setExpanded(args.value("visible").toBool());
        }
        if (guard && !isClosed())
        {
            finish(id, panelState().value(panelId));
        }
    }, UBAPIProfiles::Internal);

    if (!UBAPIProfiles::Board.testFlag(hostProfile()))
    {
        return;
    }

    mPreviousToolSettings = state().value("toolSettings").toObject();
    connect(preferences, &UBSettings::toolSettingsChanged, this, [this] {
        const QJsonObject current = state().value("toolSettings").toObject();
        QJsonObject data = current;
        data.insert("previous", std::exchange(mPreviousToolSettings, current));
        publish("toolSettingsChanged", data, UBNativeChangeScope::current());
    });
    auto* board = UBApplication::boardController;
    if (!board)
    {
        return;
    }
    connect(board, &UBBoardController::backgroundChanged, this, [this] {
        publish("backgroundChanged", backgroundState(), UBNativeChangeScope::current());
    });
    connect(board, &UBBoardController::controlViewportChanged, this, [this] {
        publish("viewChanged", viewState(), UBNativeChangeScope::current());
    });
    if (auto* view = board->controlView())
    {
        for (auto* bar : {view->horizontalScrollBar(), view->verticalScrollBar()})
        {
            if (bar)
            {
                connect(bar, &QScrollBar::valueChanged, this, [this] { publish("viewChanged", viewState(), UBNativeChangeScope::current()); });
            }
        }
    }
    if (auto* manager = board->paletteManager())
    {
        for (UBDockPalette* panel : QList<UBDockPalette*>{manager->leftPalette(), manager->rightPalette()})
        {
            if (panel)
            {
                connect(panel, &UBDockPalette::panelChanged, this, [this] { publish("panelChanged", panelState(), UBNativeChangeScope::current()); });
            }
        }
    }
}
