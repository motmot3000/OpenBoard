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
#include "api/core/UBAPIObjectObserver.h"
#include "api/core/UBAPIValue.h"
#include "core/UBApplication.h"
#include "core/UBSettings.h"
#include "domain/UBGraphicsItemEditUndoCommand.h"
#include "domain/UBGraphicsItemUndoCommand.h"
#include "domain/UBGraphicsPolygonItem.h"
#include "domain/UBGraphicsStroke.h"
#include "domain/UBGraphicsStrokesGroup.h"
#include "domain/UBSceneContentChange.h"
#include "frameworks/UBGeometryUtils.h"

#include <QJsonArray>
#include <QPointer>
#include <QSet>
#include <QUndoStack>
#include <QVector>
#include <cmath>

namespace
{
    constexpr int MaximumStrokePoints = 4096;
    constexpr int MaximumStrokeParametersBytes = 512 * 1024;
    constexpr qreal MaximumStrokeCoordinate = 1000000;
    constexpr qreal MaximumStrokeWidth = 1000;

    QList<UBGraphicsPolygonItem*> strokePolygons(const UBGraphicsScene& scene, const QUuid& uuid)
    {
        QList<UBGraphicsPolygonItem*> polygons;
        if (uuid.isNull())
        {
            return polygons;
        }
        for (auto* item : scene.items(Qt::AscendingOrder))
        {
            if (auto* polygon = dynamic_cast<UBGraphicsPolygonItem*>(item))
            {
                if (polygon->stroke() && polygon->stroke()->uuid() == uuid)
                {
                    polygons.append(polygon);
                }
            }
        }
        return polygons;
    }
}

bool UBOpenBoardAPI::prepareStrokeUpdate(const std::shared_ptr<UBGraphicsScene>& scene, const QUuid& uuid,
                                         const QJsonObject& changes,
                                         std::function<void(const std::function<void(QUndoCommand*)>&)>& apply,
                                         QString& errorCode, QString& errorMessage)
{
    apply = {};
    errorCode.clear();
    errorMessage.clear();
    const QList<UBGraphicsPolygonItem*> polygons = strokePolygons(*scene, uuid);
    if (polygons.isEmpty())
    {
        return false;
    }
    QRectF bounds;
    for (auto* polygon : polygons)
    {
        if (UBGraphicsItem::isProtected(polygon))
        {
            errorCode = "PROTECTED_CONTENT";
            errorMessage = "The stroke or its group is protected.";
            return true;
        }
        bounds = bounds.united(polygon->sceneBoundingRect());
    }

    using namespace UBAPIValue;
    const auto geometry = changes.value("geometry").toObject();
    const auto style = changes.value("style").toObject();
    const auto schema = objectSchema({{"geometry", frameSchema(false)}, {"style", objectSchema({{"color", colorSchema()}})}});
    if (!validate(changes, schema) || (geometry.isEmpty() && style.isEmpty()))
    {
        errorCode = "INVALID_ARGUMENT";
        errorMessage = "Stroke edits accept a scene frame and a color.";
        return true;
    }
    const qreal width = geometry.value("width").toDouble(bounds.width());
    const qreal height = geometry.value("height").toDouble(bounds.height());
    const bool hasColor = style.contains("color");
    const QColor color = hasColor ? UBAPIValue::color(style.value("color")) : polygons.first()->color();
    if (width <= 0 || height <= 0 || width > 1000000 || height > 1000000 || bounds.isEmpty() || !color.isValid())
    {
        errorCode = "INVALID_ARGUMENT";
        errorMessage = "The stroke frame and color must be valid.";
        return true;
    }
    const bool hasGeometry = !geometry.isEmpty();
    QTransform delta;
    if (hasGeometry)
    {
        delta = QTransform::fromTranslate(-bounds.x(), -bounds.y())
              * QTransform::fromScale(width / bounds.width(), height / bounds.height())
              * QTransform::fromTranslate(geometry.value("x").toDouble(bounds.x()),
                                          geometry.value("y").toDouble(bounds.y()));
    }
    for (auto* polygon : polygons)
    {
        if (hasGeometry && !validSceneTransform(polygon->sceneTransform() * delta))
        {
            errorCode = "INVALID_ARGUMENT";
            errorMessage = "The resulting stroke transform is out of range.";
            return true;
        }
        if (polygon->parentItem() && !polygon->parentItem()->sceneTransform().isInvertible())
        {
            errorCode = "UNSUPPORTED";
            errorMessage = "The stroke group has a singular transform.";
            return true;
        }
    }

    apply = [polygons, delta, hasGeometry, hasColor, color](const std::function<void(QUndoCommand*)>& pushUndo)
    {
        QList<QGraphicsItem*> items;
        QList<UBGraphicsItemEditUndoCommand::State> before;
        QList<UBGraphicsItemEditUndoCommand::State> after;
        for (auto* polygon : polygons)
        {
            items.append(polygon);
            before.append(UBGraphicsItemEditUndoCommand::State(polygon));
            auto state = before.last();
            if (hasGeometry)
            {
                bool invertible = true;
                const auto parentInverse = polygon->parentItem()
                    ? polygon->parentItem()->sceneTransform().inverted(&invertible)
                    : QTransform();
                // Normalize for Qt's local * parent scene composition.
                const QTransform normalizedSceneTransform = polygon->parentItem()
                    ? polygon->parentItem()->sceneTransform() * polygon->sceneTransform() * delta * parentInverse
                    : polygon->sceneTransform() * delta;
                state.position = {};
                state.origin = {};
                state.rotation = 0;
                state.scale = 1;
                state.transform = parentInverse * normalizedSceneTransform;
            }
            if (hasColor)
            {
                state.color = state.darkColor = state.lightColor = color;
            }
            after.append(state);
        }
        for (int index = 0; index < items.size(); ++index)
        {
            after[index].apply(items[index]);
        }
        pushUndo(new UBGraphicsItemEditUndoCommand(items, before));
    };
    return true;
}

bool UBOpenBoardAPI::prepareStrokeRemoval(const std::shared_ptr<UBGraphicsScene>& scene, const QUuid& uuid,
                                          QList<QGraphicsItem*>& polygons, QString& errorCode, QString& errorMessage)
{
    polygons.clear();
    errorCode.clear();
    errorMessage.clear();
    const QList<UBGraphicsPolygonItem*> found = strokePolygons(*scene, uuid);
    if (found.isEmpty())
    {
        return false;
    }
    for (auto* polygon : found)
    {
        if (UBGraphicsItem::isProtected(polygon))
        {
            errorCode = "PROTECTED_CONTENT";
            errorMessage = "The stroke or its group is protected.";
            return true;
        }
        polygons.append(polygon);
    }
    return true;
}

void UBOpenBoardAPI::removeStrokePolygons(const std::shared_ptr<UBGraphicsScene>& scene,
                                          const QList<QGraphicsItem*>& polygons)
{
    QSet<QGraphicsItem*> removed;
    for (auto* item : polygons)
    {
        auto* polygon = dynamic_cast<UBGraphicsPolygonItem*>(item);
        if (!polygon || polygon->scene() != scene)
        {
            continue;
        }
        if (polygon->strokesGroup())
        {
            polygon->strokesGroup()->removeFromGroup(polygon);
        }
        UBGraphicsItem::detach(polygon);
        scene->removeItem(polygon);
        removed.insert(polygon);
    }
    if (!removed.isEmpty() && scene->isURStackIsEnabled())
    {
        UBApplication::undoStack->push(new UBGraphicsItemUndoCommand(scene, removed, {}));
    }
}

// Handles removeObject/duplicateObject/updateObject when objectId designates a logical
// stroke (a set of polygon fragments) rather than a single item. Returns true when the
// identifier resolved to a stroke and the command was fully handled, including failure
// replies; false lets the caller treat the object as a regular item.
bool UBOpenBoardAPI::editStroke(const QString& command, const QString& id, const QJsonObject& parameters,
                               const std::shared_ptr<UBGraphicsScene>& scene)
{
    const QUuid uuid(parameters.value("objectId").toString());
    const QList<UBGraphicsPolygonItem*> polygons = strokePolygons(*scene, uuid);
    if (polygons.isEmpty())
    {
        return false;
    }

    std::function<void(const std::function<void(QUndoCommand*)>&)> applyUpdate;
    QList<QGraphicsItem*> removalPolygons;
    QString errorCode;
    QString errorMessage;
    if (command == "updateObject")
    {
        prepareStrokeUpdate(scene, uuid, parameters.value("changes").toObject(), applyUpdate, errorCode, errorMessage);
    }
    else if (command == "removeObject")
    {
        prepareStrokeRemoval(scene, uuid, removalPolygons, errorCode, errorMessage);
    }
    else
    {
        for (auto* polygon : polygons)
        {
            if (UBGraphicsItem::isProtected(polygon))
            {
                errorCode = "PROTECTED_CONTENT";
                errorMessage = "The stroke or its group is protected.";
                break;
            }
        }
    }
    if (!errorCode.isEmpty())
    {
        fail(id, errorCode, errorMessage);
        return true;
    }

    QPointer<UBOpenBoardAPI> guard(this);
    QUuid resultId = uuid;
    QJsonObject result;
    {
        UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
        if (command == "removeObject")
        {
            removeStrokePolygons(scene, removalPolygons);
            scene->updateSelectionFrame();
            result.insert("objectId", uuid.toString(QUuid::WithoutBraces));
        }
        else if (command == "duplicateObject")
        {
            const QJsonObject offsetValue = parameters.value("offset").toObject();
            const QTransform shift = QTransform::fromTranslate(offsetValue.value("x").toDouble(0),
                                                               offsetValue.value("y").toDouble(0));
            // Copy only live fragments: the stroke also retains erased polygons for native undo.
            auto* group = new UBGraphicsStrokesGroup;
            auto* stroke = new UBGraphicsStroke(scene);
            stroke->setDrawingAttributes(polygons.first()->stroke()->drawingTool(), polygons.first()->stroke()->nominalWidth());
            resultId = stroke->uuid();
            for (auto* polygon : polygons)
            {
                auto* copy = static_cast<UBGraphicsPolygonItem*>(UBItem::clone(polygon, UBItem::ClonePurpose::Duplicate));
                copy->setTransformOriginPoint({});
                copy->setRotation(0);
                copy->setScale(1);
                copy->setPos(0, 0);
                copy->setTransform(polygon->sceneTransform() * shift);
                copy->setOpacity(polygon->effectiveOpacity());
                copy->setStroke(stroke);
                copy->setStrokesGroup(group);
                group->addToGroup(copy);
            }
            scene->addContentItem(group);
        }
        else
        {
            const bool useUndo = scene->isURStackIsEnabled();
            applyUpdate([useUndo](QUndoCommand* command)
            {
                if (useUndo)
                {
                    UBApplication::undoStack->push(command);
                }
                else
                {
                    delete command;
                }
            });
        }
        if (command != "removeObject")
            result.insert("object", UBAPIObjectObserver::capture(*scene, canUnlock()).objects.value(resultId.toString(QUuid::WithoutBraces)));
    }
    if (guard && !isClosed())
    {
        result.insert("sequence", static_cast<double>(mSequence));
        finish(id, result);
    }
    return true;
}

std::unique_ptr<QGraphicsItem> UBOpenBoardAPI::buildStrokeItem(const std::shared_ptr<UBGraphicsScene>& scene,
                                                               const QJsonObject& parameters,
                                                               QString& strokeId,
                                                               QString& errorCode, QString& errorMessage) const
{
    strokeId.clear();
    errorCode.clear();
    errorMessage.clear();

    const QString tool = parameters.value("tool").toString(QStringLiteral("pen"));
    if (tool != QLatin1String("pen") && tool != QLatin1String("marker"))
    {
        errorCode = "INVALID_ARGUMENT";
        errorMessage = "Stroke tool must be pen or marker.";
        return {};
    }
    const bool isMarker = tool == QLatin1String("marker");

    auto* preferences = UBSettings::settings();
    const qreal defaultWidth = isMarker ? preferences->currentMarkerWidth() : preferences->currentPenWidth();
    const qreal width = parameters.contains("width") ? parameters.value("width").toDouble() : defaultWidth;
    if (!std::isfinite(width) || width <= 0 || width > MaximumStrokeWidth)
    {
        errorCode = "INVALID_ARGUMENT";
        errorMessage = "Stroke width must be positive and at most 1000.";
        return {};
    }

    QColor colorOnLight;
    QColor colorOnDark;
    QColor activeColor;
    if (parameters.contains("color"))
    {
        const QColor parsed = UBAPIValue::color(parameters.value("color"));
        if (!parsed.isValid())
        {
            errorCode = "INVALID_ARGUMENT";
            errorMessage = "Colors must use #RRGGBB with a separate opacity.";
            return {};
        }
        colorOnLight = colorOnDark = activeColor = parsed;
    }
    else
    {
        colorOnLight = isMarker ? preferences->markerColor(false) : preferences->penColor(false);
        colorOnDark = isMarker ? preferences->markerColor(true) : preferences->penColor(true);
        activeColor = scene->isDarkBackground() ? colorOnDark : colorOnLight;
    }

    const QJsonArray rawPoints = parameters.value("points").toArray();
    if (rawPoints.size() < 2 || rawPoints.size() > MaximumStrokePoints)
    {
        errorCode = "INVALID_ARGUMENT";
        errorMessage = "A stroke requires between 2 and 4096 points.";
        return {};
    }
    QVector<QPointF> collapsed;
    collapsed.reserve(rawPoints.size());
    for (const auto& entry : rawPoints)
    {
        const QJsonObject pointObj = entry.toObject();
        const qreal x = pointObj.value("x").toDouble();
        const qreal y = pointObj.value("y").toDouble();
        if (!std::isfinite(x) || !std::isfinite(y)
            || std::abs(x) > MaximumStrokeCoordinate || std::abs(y) > MaximumStrokeCoordinate)
        {
            errorCode = "INVALID_ARGUMENT";
            errorMessage = "Stroke point coordinates must be finite and bounded.";
            return {};
        }
        const QPointF pt(x, y);
        if (collapsed.isEmpty() || collapsed.last() != pt)
        {
            collapsed.append(pt);
        }
    }

    const auto configurePolygon = [&](UBGraphicsPolygonItem* polygon)
    {
        polygon->setColor(activeColor);
        polygon->setColorOnDarkBackground(colorOnDark);
        polygon->setColorOnLightBackground(colorOnLight);
        polygon->setData(UBGraphicsItemData::ItemLayerType, QVariant(UBItemLayerType::Graphic));
        polygon->setFillRule(Qt::WindingFill);
        return polygon;
    };

    QList<UBGraphicsPolygonItem*> polygons;
    if (collapsed.size() == 1)
    {
        const QPolygonF dot = UBGeometryUtils::lineToPolygon(collapsed.first(), collapsed.first(), width, width);
        polygons.append(configurePolygon(new UBGraphicsPolygonItem(dot)));
    }
    else if (collapsed.size() == 2)
    {
        polygons.append(configurePolygon(new UBGraphicsPolygonItem(QLineF(collapsed[0], collapsed[1]), width)));
    }
    else
    {
        // Match UBGraphicsStroke::simplify(): split at sharp angles and every 20 points for translucent ink.
        const bool translucent = activeColor.alphaF() < 1.0;
        QList<QPair<QPointF, qreal>> chunk;
        int i = 0;
        while (i < collapsed.size())
        {
            bool flushChunk = false;
            chunk.append({collapsed[i], width});
            if (chunk.size() > 1 && i < collapsed.size() - 1)
            {
                const qreal angle = qFabs(UBGeometryUtils::angle(collapsed[i - 1], collapsed[i], collapsed[i + 1]));
                if (angle < 150.0)
                {
                    flushChunk = true;
                }
            }
            if (translucent && chunk.size() % 20 == 0)
            {
                flushChunk = true;
            }
            if (flushChunk)
            {
                auto* polyItem = configurePolygon(new UBGraphicsPolygonItem(
                    UBGeometryUtils::curveToPolygon(chunk, true, true)));
                if (translucent)
                {
                    for (auto* prev : polygons)
                    {
                        polyItem->subtract(prev);
                    }
                }
                polygons.append(polyItem);
                chunk.clear();
                --i;
            }
            ++i;
        }
        if (!chunk.isEmpty())
        {
            auto* polyItem = configurePolygon(new UBGraphicsPolygonItem(
                UBGeometryUtils::curveToPolygon(chunk, true, true)));
            if (translucent)
            {
                for (auto* prev : polygons)
                {
                    polyItem->subtract(prev);
                }
            }
            polygons.append(polyItem);
        }
    }

    auto group = std::make_unique<UBGraphicsStrokesGroup>();
    auto* stroke = new UBGraphicsStroke(scene);
    stroke->setDrawingAttributes(tool, width);
    strokeId = stroke->uuid().toString(QUuid::WithoutBraces);
    for (auto* polyItem : polygons)
    {
        polyItem->setStroke(stroke);
        polyItem->setStrokesGroup(group.get());
        group->addToGroup(polyItem);
    }
    return group;
}

void UBOpenBoardAPI::registerStrokeCommands()
{
    using namespace UBAPIValue;
    const QJsonObject pointsSchema{
        {"type", "array"},
        {"items", pointSchema()},
        {"minItems", 2},
        {"maxItems", MaximumStrokePoints}
    };
    registerCommand("addStroke", objectSchema({
        {"documentId", string()},
        {"pageId", string()},
        {"points", pointsSchema},
        {"tool", enumeration({"pen", "marker"})},
        {"color", colorSchema()},
        {"width", number()}
    }, {"documentId", "pageId", "points"}),
        [this](const QString& id, const QJsonObject& parameters)
    {
        const auto scene = requireScene(id, parameters.value("documentId").toString(),
                                        parameters.value("pageId").toString(), true);
        if (!scene)
        {
            return;
        }
        QString strokeId;
        QString errorCode;
        QString errorMessage;
        auto group = buildStrokeItem(scene, parameters, strokeId, errorCode, errorMessage);
        if (!group)
        {
            fail(id, errorCode, errorMessage);
            return;
        }
        QPointer<UBOpenBoardAPI> guard(this);
        QJsonObject created;
        {
            UBSceneContentChange change(scene.get(), UBNativeChange::api(id),
                                        UBGraphicsScene::ContentGesture::Stroke);
            scene->addContentItem(group.release());
            created = UBAPIObjectObserver::capture(*scene, canUnlock()).objects.value(strokeId);
        }
        if (guard && !isClosed())
        {
            finish(id, QJsonObject{{"object", created}, {"sequence", static_cast<double>(mSequence)}});
        }
    }, UBAPIProfiles::Board, MaximumStrokeParametersBytes);
}
