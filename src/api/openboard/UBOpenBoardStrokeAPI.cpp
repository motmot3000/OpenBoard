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
#include "domain/UBGraphicsItemEditUndoCommand.h"
#include "domain/UBGraphicsItemUndoCommand.h"
#include "domain/UBGraphicsPolygonItem.h"
#include "domain/UBGraphicsStroke.h"
#include "domain/UBSceneContentChange.h"

#include <QSet>
#include <QUndoStack>
#include <cmath>

namespace
{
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
    for (auto* polygon : polygons)
    {
        if (polygon->parentItem() && !polygon->parentItem()->sceneTransform().isInvertible())
        {
            errorCode = "UNSUPPORTED";
            errorMessage = "The stroke group has a singular transform.";
            return true;
        }
    }

    const bool hasGeometry = !geometry.isEmpty();
    apply = [polygons, geometry, hasGeometry, hasColor, color](const std::function<void(QUndoCommand*)>& pushUndo)
    {
        QRectF currentBounds;
        for (auto* polygon : polygons)
        {
            currentBounds = currentBounds.united(polygon->sceneBoundingRect());
        }
        QTransform delta;
        if (hasGeometry && !currentBounds.isEmpty())
        {
            const qreal targetWidth = geometry.value("width").toDouble(currentBounds.width());
            const qreal targetHeight = geometry.value("height").toDouble(currentBounds.height());
            delta = QTransform::fromTranslate(-currentBounds.x(), -currentBounds.y())
                  * QTransform::fromScale(targetWidth / currentBounds.width(), targetHeight / currentBounds.height())
                  * QTransform::fromTranslate(geometry.value("x").toDouble(currentBounds.x()),
                                              geometry.value("y").toDouble(currentBounds.y()));
        }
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
                state.position = {};
                state.origin = {};
                state.rotation = 0;
                state.scale = 1;
                state.transform = polygon->sceneTransform() * delta * parentInverse;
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
