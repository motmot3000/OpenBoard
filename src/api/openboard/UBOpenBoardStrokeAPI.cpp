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

#include <QUndoStack>
#include <cmath>

// Handles removeObject/duplicateObject/updateObject when objectId designates a logical
// stroke (a set of polygon fragments) rather than a single item. Returns true when the
// identifier resolved to a stroke and the command was fully handled, including failure
// replies; false lets the caller treat the object as a regular item.
bool UBOpenBoardAPI::editStroke(const QString& command, const QString& id, const QJsonObject& parameters,
                               const std::shared_ptr<UBGraphicsScene>& scene)
{
    const QUuid uuid(parameters.value("objectId").toString());
    QList<UBGraphicsPolygonItem*> polygons;
    QRectF bounds;
    for (auto* item : scene->items(Qt::AscendingOrder))
        if (auto* polygon = dynamic_cast<UBGraphicsPolygonItem*>(item))
            if (polygon->stroke() && polygon->stroke()->uuid() == uuid)
            {
                polygons.append(polygon);
                bounds = bounds.united(polygon->sceneBoundingRect());
            }
    if (polygons.isEmpty()) return false;
    for (auto* polygon : polygons)
        if (UBGraphicsItem::isProtected(polygon))
        {
            fail(id, "PROTECTED_CONTENT", "The stroke or its group is protected.");
            return true;
        }

    QList<QGraphicsItem*> items;
    QList<UBGraphicsItemEditUndoCommand::State> before, after;
    if (command == "updateObject")
    {
        using namespace UBAPIValue;
        const auto changes = parameters.value("changes").toObject();
        const auto geometry = changes.value("geometry").toObject();
        const auto style = changes.value("style").toObject();
        const auto schema = objectSchema({{"geometry", frameSchema(false)}, {"style", objectSchema({{"color", colorSchema()}})}});
        if (!validate(changes, schema) || (geometry.isEmpty() && style.isEmpty()))
        {
            fail(id, "INVALID_ARGUMENT", "Stroke edits accept a scene frame and a color.");
            return true;
        }
        const qreal width = geometry.value("width").toDouble(bounds.width());
        const qreal height = geometry.value("height").toDouble(bounds.height());
        const QColor color = style.contains("color") ? UBAPIValue::color(style.value("color")) : polygons.first()->color();
        if (width <= 0 || height <= 0 || width > 1000000 || height > 1000000 || bounds.isEmpty() || !color.isValid())
        {
            fail(id, "INVALID_ARGUMENT", "The stroke frame and color must be valid.");
            return true;
        }
        const QTransform delta = QTransform::fromTranslate(-bounds.x(), -bounds.y()) *
            QTransform::fromScale(width / bounds.width(), height / bounds.height()) *
            QTransform::fromTranslate(geometry.value("x").toDouble(bounds.x()), geometry.value("y").toDouble(bounds.y()));
        for (auto* polygon : polygons)
        {
            bool invertible = true;
            const auto parentInverse = polygon->parentItem() ? polygon->parentItem()->sceneTransform().inverted(&invertible) : QTransform();
            if (!invertible) { fail(id, "UNSUPPORTED", "The stroke group has a singular transform."); return true; }
            items.append(polygon);
            before.append(UBGraphicsItemEditUndoCommand::State(polygon));
            auto state = before.last();
            state.position = state.origin = {};
            state.rotation = 0;
            state.scale = 1;
            state.transform = polygon->sceneTransform() * delta * parentInverse;
            if (style.contains("color")) state.color = state.darkColor = state.lightColor = color;
            after.append(state);
        }
    }

    QPointer<UBOpenBoardAPI> guard(this);
    QUuid resultId = uuid;
    QJsonObject result;
    {
        UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
        if (command == "removeObject")
        {
            QSet<QGraphicsItem*> removed;
            for (auto* polygon : polygons)
            {
                if (polygon->strokesGroup())
                    polygon->strokesGroup()->removeFromGroup(polygon);
                UBGraphicsItem::detach(polygon);
                scene->removeItem(polygon);
                removed.insert(polygon);
            }
            if (scene->isURStackIsEnabled())
                UBApplication::undoStack->push(new UBGraphicsItemUndoCommand(scene, removed, {}));
            result.insert("objectId", uuid.toString(QUuid::WithoutBraces));
        }
        else if (command == "duplicateObject")
        {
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
                copy->setTransform(polygon->sceneTransform());
                copy->setOpacity(polygon->effectiveOpacity());
                copy->setStroke(stroke);
                copy->setStrokesGroup(group);
                group->addToGroup(copy);
            }
            scene->addContentItem(group);
        }
        else
        {
            for (int index = 0; index < items.size(); ++index) after[index].apply(items[index]);
            if (scene->isURStackIsEnabled()) UBApplication::undoStack->push(new UBGraphicsItemEditUndoCommand(items, before));
        }
        if (command != "removeObject")
            result.insert("object", UBAPIObjectObserver::capture(*scene).objects.value(resultId.toString(QUuid::WithoutBraces)));
    }
    if (guard && !isClosed())
    {
        result.insert("sequence", static_cast<double>(mSequence));
        finish(id, result);
    }
    return true;
}
