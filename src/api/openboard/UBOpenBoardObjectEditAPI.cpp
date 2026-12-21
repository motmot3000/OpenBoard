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
#include "domain/UBGraphicsGroupContainerItem.h"
#include "domain/UBGraphicsItemEditUndoCommand.h"
#include "domain/UBGraphicsItemUndoCommand.h"
#include "domain/UBGraphicsPolygonItem.h"
#include "domain/UBGraphicsStroke.h"
#include "domain/UBGraphicsStrokesGroup.h"
#include "domain/UBGraphicsTextItem.h"
#include "domain/UBSceneContentChange.h"

#include <QHash>
#include <QSet>
#include <QSignalBlocker>
#include <QTextBlockFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QUndoStack>
#include <algorithm>
#include <cmath>

namespace
{
    constexpr int MaximumBatchItems = 128;
    constexpr int MaximumSelectionItems = 256;
    constexpr qreal MaximumOffset = 1000000;

    bool validSize(qreal value) { return std::isfinite(value) && value > 0 && value <= 1000000; }

    bool validOffset(const QJsonObject& parameters, QPointF& offset)
    {
        offset = {};
        if (!parameters.contains("offset"))
        {
            return true;
        }
        const QJsonObject value = parameters.value("offset").toObject();
        const qreal dx = value.value("x").toDouble();
        const qreal dy = value.value("y").toDouble();
        if (!std::isfinite(dx) || !std::isfinite(dy)
            || std::abs(dx) > MaximumOffset || std::abs(dy) > MaximumOffset)
        {
            return false;
        }
        offset = {dx, dy};
        return true;
    }

    bool textStyle(const QJsonObject& style, QFont& font, QColor& color)
    {
        if (style.contains("fontFamily"))
        {
            if (style.value("fontFamily").toString().trimmed().isEmpty())
                return false;
            font.setFamily(style.value("fontFamily").toString());
        }
        if (style.contains("fontSize"))
        {
            const qreal size = style.value("fontSize").toDouble();
            if (!validSize(size) || size > 1000)
                return false;
            font.setPointSizeF(size);
        }
        if (style.contains("bold")) font.setBold(style.value("bold").toBool());
        if (style.contains("italic")) font.setItalic(style.value("italic").toBool());
        if (style.contains("underline")) font.setUnderline(style.value("underline").toBool());
        if (style.contains("color")) color = UBAPIValue::color(style.value("color"));
        return color.isValid();
    }

    struct ResolvedTextRun
    {
        QString text;
        QFont font;
        QColor color;
    };

    bool parseTextRuns(const QJsonArray& runs, const QFont& baseFont, const QColor& baseColor,
                       QList<ResolvedTextRun>& out)
    {
        out.clear();
        if (runs.isEmpty())
        {
            return false;
        }
        out.reserve(runs.size());
        for (const auto& entryValue : runs)
        {
            const QJsonObject entry = entryValue.toObject();
            QFont runFont = baseFont;
            QColor runColor = baseColor;
            if (entry.contains("style") && !textStyle(entry.value("style").toObject(), runFont, runColor))
            {
                return false;
            }
            out.append({entry.value("text").toString(), runFont, runColor});
        }
        return true;
    }

    // Apply only explicitly requested character style keys so unrelated per-run styles survive.
    QTextCharFormat partialTextCharFormat(const QJsonObject& style, const QFont& font, const QColor& color)
    {
        QTextCharFormat format;
        if (style.contains("fontFamily"))
        {
            format.setFontFamilies({font.family()});
        }
        if (style.contains("fontSize"))
        {
            format.setFontPointSize(font.pointSizeF());
        }
        if (style.contains("bold"))
        {
            format.setFontWeight(font.bold() ? QFont::Bold : QFont::Normal);
        }
        if (style.contains("italic"))
        {
            format.setFontItalic(font.italic());
        }
        if (style.contains("underline"))
        {
            format.setFontUnderline(font.underline());
        }
        if (style.contains("color"))
        {
            format.setForeground(color);
        }
        return format;
    }

    // The own value ignores the temporary top layer of a selected object.
    qreal stackValue(const QGraphicsItem* item)
    {
        const QVariant ownZ = item->data(UBGraphicsItemData::ItemOwnZValue);
        return ownZ.isValid() ? ownZ.toReal() : item->zValue();
    }

    // Objects sharing the parent and the native z layer of an item, from bottom to top; empty when the
    // item cannot be restacked.
    QList<QGraphicsItem*> stackedSiblings(const UBGraphicsScene& scene, const QGraphicsItem* item)
    {
        if (!UBAPIObjectObserver::isRestackable(*item))
        {
            return {};
        }
        const int layer = item->data(UBGraphicsItemData::itemLayerType).toInt();
        QList<QGraphicsItem*> siblings;
        for (auto* candidate : scene.items(Qt::AscendingOrder))
        {
            if (candidate->parentItem() == item->parentItem() && dynamic_cast<UBItem*>(candidate)
                && candidate->data(UBGraphicsItemData::itemLayerType).toInt() == layer)
            {
                siblings.append(candidate);
            }
        }
        std::stable_sort(siblings.begin(), siblings.end(), [](const QGraphicsItem* lower, const QGraphicsItem* upper)
        {
            return stackValue(lower) < stackValue(upper);
        });
        return siblings;
    }

    QJsonObject descriptor(const UBGraphicsScene& scene, QGraphicsItem* item, bool canUnlock)
    {
        const auto* ubItem = dynamic_cast<const UBItem*>(item);
        if (!ubItem)
            return {};
        return UBAPIObjectObserver::capture(scene, canUnlock).objects.value(ubItem->uuid().toString(QUuid::WithoutBraces));
    }

    // The own lock of the item or one of its groups, as reported by protection.locked.
    bool isLockedOrInLockedGroup(const QGraphicsItem* item)
    {
        for (auto* current = item; current; current = current->parentItem())
        {
            if (current->data(UBGraphicsItemData::ItemLocked).toBool())
            {
                return true;
            }
        }
        return false;
    }

    bool hasAncestorIn(const QGraphicsItem* item, const QSet<QGraphicsItem*>& candidates)
    {
        for (auto* ancestor = item ? item->parentItem() : nullptr; ancestor; ancestor = ancestor->parentItem())
        {
            if (candidates.contains(ancestor))
            {
                return true;
            }
        }
        return false;
    }

    void setHideWhenSelectedRecurs(QGraphicsItem* item, bool hide)
    {
        item->setData(UBGraphicsItemData::ItemIsHiddenOnDisplay, hide);
        for (auto* child : item->childItems())
        {
            setHideWhenSelectedRecurs(child, hide);
        }
    }

    bool matchesDisplayVisibility(const QGraphicsItem* item, int targetLayer)
    {
        if (item->data(UBGraphicsItemData::ItemLayerType).toInt() != targetLayer
            || item->data(UBGraphicsItemData::ItemIsHiddenOnDisplay).toBool())
        {
            return false;
        }
        for (const auto* child : item->childItems())
        {
            if (!matchesDisplayVisibility(child, targetLayer))
            {
                return false;
            }
        }
        return true;
    }

    void collectStrokeGroups(const UBGraphicsScene& scene,
                             QHash<QUuid, QSet<UBGraphicsStrokesGroup*>>& strokeGroups,
                             QHash<UBGraphicsStrokesGroup*, QSet<QUuid>>& groupStrokes)
    {
        for (auto* candidate : scene.items(Qt::AscendingOrder))
        {
            if (auto* polygon = dynamic_cast<UBGraphicsPolygonItem*>(candidate))
            {
                if (polygon->stroke())
                {
                    const QUuid strokeId = polygon->stroke()->uuid();
                    strokeGroups[strokeId].insert(polygon->strokesGroup());
                    if (polygon->strokesGroup())
                    {
                        groupStrokes[polygon->strokesGroup()].insert(strokeId);
                    }
                }
            }
        }
    }

    using UndoPusher = std::function<void(QUndoCommand*)>;

    struct PreparedItemUpdate
    {
        QGraphicsItem* item = nullptr;
        bool isLock = false;
        bool lockingChanged = false;
        bool settingBackground = false;
        std::function<void(const UndoPusher&)> apply;
    };

    bool prepareItemUpdate(const std::shared_ptr<UBGraphicsScene>& scene,
                           const UBAPIObjectObserver::Snapshot& snapshot,
                           const QUuid& uuid,
                           const QJsonObject& changes,
                           bool canUnlock,
                           PreparedItemUpdate& prepared,
                           QString& errorCode,
                           QString& errorMessage)
    {
        using namespace UBAPIValue;
        prepared = {};
        errorCode.clear();
        errorMessage.clear();

        const QString canonical = uuid.toString(QUuid::WithoutBraces);
        if (changes.contains("locked"))
        {
            if (changes.size() != 1 || !changes.value("locked").isBool())
            {
                errorCode = "INVALID_ARGUMENT";
                errorMessage = "locked takes a boolean, without other changes.";
                return false;
            }
            const bool requested = changes.value("locked").toBool();
            if (!requested && !canUnlock)
            {
                errorCode = "PERMISSION_DENIED";
                errorMessage = "Only internal hosts can unlock objects.";
                return false;
            }
            if (!snapshot.objects.contains(canonical))
            {
                errorCode = "NOT_FOUND";
                errorMessage = "The object does not exist on the requested page.";
                return false;
            }
            auto* item = scene->itemForUuid(uuid);
            if (!item)
            {
                errorCode = "UNSUPPORTED";
                errorMessage = "This logical object must be edited through its native stroke group.";
                return false;
            }
            prepared.item = item;
            auto* delegate = UBGraphicsItem::Delegate(item);
            if (!delegate)
            {
                errorCode = "UNSUPPORTED";
                errorMessage = "This object cannot be locked.";
                return false;
            }
            const bool changed = isLockedOrInLockedGroup(item) != requested;
            // Locking a group or a background would also overwrite locks that undo cannot give back.
            if (changed && requested && UBGraphicsItem::isProtected(item))
            {
                errorCode = "PROTECTED_CONTENT";
                errorMessage = "The object or its group is protected.";
                return false;
            }
            if (changed && !requested && !UBAPIObjectObserver::isUnlockable(*item, *scene))
            {
                errorCode = "PROTECTED_CONTENT";
                errorMessage = "The object is locked through its group or lies in the page background.";
                return false;
            }
            prepared.isLock = true;
            prepared.lockingChanged = changed && requested;
            prepared.apply = [scene, item, delegate, requested, changed](const UndoPusher& pushUndo)
            {
                if (!changed)
                {
                    return;
                }
                UBGraphicsItemEditUndoCommand::State before(item);
                delegate->lock(requested);
                scene->setModified(true);
                pushUndo(new UBGraphicsItemEditUndoCommand(item, before, false));
            };
            return true;
        }

        if (changes.contains("background"))
        {
            if (changes.size() != 1 || !changes.value("background").isBool())
            {
                errorCode = "INVALID_ARGUMENT";
                errorMessage = "background takes a boolean, without other changes.";
                return false;
            }
            if (!snapshot.objects.contains(canonical))
            {
                errorCode = "NOT_FOUND";
                errorMessage = "The object does not exist on the requested page.";
                return false;
            }
            auto* item = scene->itemForUuid(uuid);
            if (!item)
            {
                errorCode = "UNSUPPORTED";
                errorMessage = "This logical object must be edited through its native stroke group.";
                return false;
            }
            prepared.item = item;
            if (isLockedOrInLockedGroup(item))
            {
                errorCode = "PROTECTED_CONTENT";
                errorMessage = "The object or its group is locked.";
                return false;
            }
            if (item->parentItem())
            {
                errorCode = "UNSUPPORTED";
                errorMessage = "Grouped objects cannot be used as the page background.";
                return false;
            }
            if (!item->data(UBGraphicsItemData::ItemCanBeSetAsBackground).toBool())
            {
                errorCode = "UNSUPPORTED";
                errorMessage = "This object cannot be set as the page background.";
                return false;
            }
            const bool requested = changes.value("background").toBool();
            const bool current = scene->isBackgroundObject(item);
            const bool changed = current != requested;
            if (changed && requested && UBGraphicsItem::isProtected(item))
            {
                errorCode = "PROTECTED_CONTENT";
                errorMessage = "The object or its group is protected.";
                return false;
            }
            prepared.settingBackground = changed && requested;
            prepared.apply = [scene, item, requested, changed](const UndoPusher& pushUndo)
            {
                if (!changed)
                {
                    return;
                }
                if (requested)
                {
                    QGraphicsItem* previousBackground = scene->backgroundObject();
                    const QVariant layerData = item->data(UBGraphicsItemData::ItemLayerType);
                    const int previousLayerType = layerData.isValid() ? layerData.toInt() : UBItemLayerType::Object;
                    const auto previousZLayerType = static_cast<itemLayerType::Enum>(
                        item->data(UBGraphicsItemData::itemLayerType).toInt());
                    const qreal previousZValue = stackValue(item);
                    item->setSelected(false);
                    scene->setAsBackgroundObject(item, false);
                    scene->updateSelectionFrame();
                    scene->setModified(true);
                    pushUndo(new UBGraphicsBackgroundUndoCommand(scene, item, previousBackground, true,
                                                                 previousLayerType, previousZLayerType, previousZValue));
                }
                else
                {
                    scene->unsetBackgroundObject();
                    const qreal assignedZ = scene->assignObjectLayer(item);
                    scene->setModified(true);
                    pushUndo(new UBGraphicsBackgroundUndoCommand(scene, item, nullptr, false,
                                                                 UBItemLayerType::Object, itemLayerType::ObjectItem,
                                                                 assignedZ));
                }
            };
            return true;
        }

        if (!snapshot.objects.contains(canonical))
        {
            errorCode = "NOT_FOUND";
            errorMessage = "The object does not exist on the requested page.";
            return false;
        }
        auto* item = scene->itemForUuid(uuid);
        if (!item)
        {
            errorCode = "UNSUPPORTED";
            errorMessage = "This logical object must be edited through its native stroke group.";
            return false;
        }
        prepared.item = item;

        if (UBGraphicsItem::isProtected(item))
        {
            errorCode = "PROTECTED_CONTENT";
            errorMessage = "The object or its group is protected.";
            return false;
        }

        if (changes.contains("zOrder"))
        {
            static const QStringList destinations{"front", "back", "forward", "backward"};
            const QString destination = changes.value("zOrder").toString();
            if (changes.size() != 1 || !destinations.contains(destination))
            {
                errorCode = "INVALID_ARGUMENT";
                errorMessage = "zOrder takes front, back, forward or backward, without other changes.";
                return false;
            }
            if (stackedSiblings(*scene, item).indexOf(item) < 0)
            {
                errorCode = "UNSUPPORTED";
                errorMessage = "This object has no native stacking layer.";
                return false;
            }
            prepared.apply = [scene, item, destination](const UndoPusher& pushUndo)
            {
                auto siblings = stackedSiblings(*scene, item);
                const int from = siblings.indexOf(item);
                if (from < 0)
                {
                    return;
                }
                const int last = static_cast<int>(siblings.size()) - 1;
                const int to = destination == "front" ? last
                             : destination == "back" ? 0
                             : destination == "forward" ? std::min(from + 1, last)
                             : std::max(from - 1, 0);
                if (to == from)
                {
                    return;
                }
                siblings.move(from, to);
                // Raising the object, then every sibling now above it, keeps the other objects in place.
                const auto touched = siblings.mid(to);
                QList<UBGraphicsItemEditUndoCommand::State> before;
                for (auto* sibling : touched)
                {
                    before.append(UBGraphicsItemEditUndoCommand::State(sibling));
                }
                // The native restacking selects each raised object: the selection is put back afterwards.
                const auto selection = scene->selectedItems();
                for (auto* sibling : touched)
                {
                    scene->changeZLevelTo(sibling, UBZLayerController::top);
                }
                scene->clearSelection();
                for (auto* selected : selection)
                {
                    selected->setSelected(true);
                }
                scene->setModified(true);
                pushUndo(new UBGraphicsItemEditUndoCommand(touched, before));
            };
            return true;
        }

        auto* shape = dynamic_cast<UBGraphicsShapeItem*>(item);
        auto* text = dynamic_cast<UBGraphicsTextItem*>(item);
        QJsonObject geometryProperties{{"sceneTransform", QJsonObject{{"type", "array"}, {"items", coordinate()},
            {"minItems", 9}, {"maxItems", 9}}}};
        QStringList coordinates;
        if (shape)
        {
            const auto kind = shape->definition().kind;
            if (UBGraphicsShapeItem::isBoxKind(kind))
            {
                coordinates = QStringList{"x", "y", "width", "height"};
            }
            else if (UBGraphicsShapeItem::isLineKind(kind))
            {
                coordinates = QStringList{"x1", "y1", "x2", "y2"};
            }
            else if (UBGraphicsShapeItem::isPointListKind(kind))
            {
                geometryProperties.insert("points", QJsonObject{
                    {"type", "array"}, {"items", pointSchema()},
                    {"minItems", kind == UBGraphicsShapeItem::Kind::Polygon ? 3 : 2}, {"maxItems", 1024}});
            }
            else if (UBGraphicsShapeItem::isCircleKind(kind))
            {
                coordinates = QStringList{"cx", "cy", "radius"};
            }
            else if (UBGraphicsShapeItem::isArcKind(kind))
            {
                coordinates = QStringList{"cx", "cy", "radius", "startAngle", "spanAngle"};
            }
        }
        else
        {
            coordinates = QStringList{"x", "y", "width", "height"};
        }
        for (const auto& key : coordinates)
        {
            geometryProperties.insert(key, coordinate());
        }
        QJsonObject properties{{"geometry", UBAPIRequestDispatcher::objectSchema(geometryProperties)}};
        if (UBGraphicsItem::Delegate(item))
        {
            properties.insert("hiddenOnDisplay", boolean());
        }
        if (shape)
        {
            QJsonObject style{{"outline", colorSchema()}, {"thickness", coordinate()}};
            if (UBGraphicsShapeItem::hasFill(shape->definition().kind))
            {
                style.insert("fill", colorSchema());
            }
            properties.insert("style", UBAPIRequestDispatcher::objectSchema(style));
        }
        if (text)
        {
            properties.insert("text", string());
            properties.insert("runs", textRunsSchema());
            properties.insert("style", textStyleSchema());
        }
        for (auto it = changes.begin(); it != changes.end(); ++it)
        {
            if (!properties.contains(it.key()))
            {
                errorCode = "UNSUPPORTED";
                errorMessage = "This object does not support editing " + it.key() + '.';
                return false;
            }
            if (it.value().isObject())
            {
                for (const auto& key : it.value().toObject().keys())
                {
                    if (!properties.value(it.key()).toObject().value("properties").toObject().contains(key))
                    {
                        errorCode = "UNSUPPORTED";
                        errorMessage = "This object does not support " + it.key() + '.' + key + '.';
                        return false;
                    }
                }
            }
        }
        if (changes.isEmpty() || !UBAPIRequestDispatcher::validate(changes, UBAPIRequestDispatcher::objectSchema(properties))
            || (!changes.contains("text") && !changes.contains("runs") && !changes.contains("hiddenOnDisplay")
                && changes.value("geometry").toObject().isEmpty()
                && changes.value("style").toObject().isEmpty()))
        {
            errorCode = "INVALID_ARGUMENT";
            errorMessage = "Provide a nonempty, typed set of editable properties.";
            return false;
        }
        if (changes.contains("text") && changes.contains("runs"))
        {
            errorCode = "INVALID_ARGUMENT";
            errorMessage = "Supply either text or runs, not both.";
            return false;
        }

        UBGraphicsItemEditUndoCommand::State validated(item);
        const auto geometry = changes.value("geometry").toObject();
        const auto style = changes.value("style").toObject();
        if (shape)
        {
            const auto kind = validated.shape.kind;
            if (UBGraphicsShapeItem::isBoxKind(kind) || UBGraphicsShapeItem::isLineKind(kind))
            {
                const bool box = UBGraphicsShapeItem::isBoxKind(kind);
                qreal values[]{validated.shape.first.x(), validated.shape.first.y(),
                               validated.shape.second.x(), validated.shape.second.y()};
                if (box)
                {
                    values[2] -= values[0];
                    values[3] -= values[1];
                }
                for (int index = 0; index < 4; ++index)
                {
                    if (geometry.contains(coordinates[index]))
                    {
                        values[index] = geometry.value(coordinates[index]).toDouble();
                    }
                }
                validated.shape.first = {values[0], values[1]};
                validated.shape.second = {values[2], values[3]};
                if (box)
                {
                    validated.shape.second += validated.shape.first;
                }
            }
            else if (UBGraphicsShapeItem::isPointListKind(kind))
            {
                if (geometry.contains("points"))
                {
                    const QJsonArray rawPoints = geometry.value("points").toArray();
                    validated.shape.points.clear();
                    validated.shape.points.reserve(rawPoints.size());
                    for (const auto& entry : rawPoints)
                    {
                        const QJsonObject pointObj = entry.toObject();
                        validated.shape.points.append(QPointF(pointObj.value("x").toDouble(),
                                                              pointObj.value("y").toDouble()));
                    }
                }
            }
            else if (UBGraphicsShapeItem::isCircleKind(kind) || UBGraphicsShapeItem::isArcKind(kind))
            {
                if (geometry.contains("cx"))
                {
                    validated.shape.center.setX(geometry.value("cx").toDouble());
                }
                if (geometry.contains("cy"))
                {
                    validated.shape.center.setY(geometry.value("cy").toDouble());
                }
                if (geometry.contains("radius"))
                {
                    validated.shape.radius = geometry.value("radius").toDouble();
                }
                if (UBGraphicsShapeItem::isArcKind(kind))
                {
                    if (geometry.contains("startAngle"))
                    {
                        validated.shape.startAngle = geometry.value("startAngle").toDouble();
                    }
                    if (geometry.contains("spanAngle"))
                    {
                        validated.shape.spanAngle = geometry.value("spanAngle").toDouble();
                    }
                }
            }
            if (style.contains("outline"))
            {
                validated.shape.outline = UBAPIValue::color(style.value("outline"));
            }
            if (style.contains("fill"))
            {
                validated.shape.fill = UBAPIValue::color(style.value("fill"));
            }
            if (style.contains("thickness"))
            {
                validated.shape.thickness = style.value("thickness").toDouble();
            }
            UBGraphicsShapeItem candidate;
            if (!candidate.setDefinition(validated.shape))
            {
                errorCode = "INVALID_ARGUMENT";
                errorMessage = "The resulting shape geometry or style is invalid.";
                return false;
            }
        }
        if (text && !textStyle(style, validated.font, validated.color))
        {
            errorCode = "INVALID_ARGUMENT";
            errorMessage = "The text style is invalid.";
            return false;
        }
        if (text && style.contains("color"))
        {
            validated.darkColor = validated.lightColor = validated.color;
        }
        QList<ResolvedTextRun> resolvedRuns;
        if (text && changes.contains("runs")
            && !parseTextRuns(changes.value("runs").toArray(), validated.font, validated.color, resolvedRuns))
        {
            errorCode = "INVALID_ARGUMENT";
            errorMessage = "Each text run must have a valid font and color.";
            return false;
        }

        QTransform sceneTransform = item->sceneTransform();
        if (geometry.contains("sceneTransform"))
        {
            const auto matrix = geometry.value("sceneTransform").toArray();
            sceneTransform = QTransform(matrix[0].toDouble(), matrix[1].toDouble(), matrix[2].toDouble(),
                                        matrix[3].toDouble(), matrix[4].toDouble(), matrix[5].toDouble(),
                                        matrix[6].toDouble(), matrix[7].toDouble(), matrix[8].toDouble());
            if (!validSceneTransform(sceneTransform))
            {
                errorCode = "INVALID_ARGUMENT";
                errorMessage = "The scene transform must be bounded, affine and invertible.";
                return false;
            }
        }
        const bool applyTransform = !geometry.isEmpty() && (!shape || geometry.contains("sceneTransform"));
        if (!shape)
        {
            const QSizeF size = item->boundingRect().size();
            const qreal xScale = std::hypot(sceneTransform.m11(), sceneTransform.m12());
            const qreal yScale = std::hypot(sceneTransform.m21(), sceneTransform.m22());
            const qreal currentWidth = text ? size.width() : size.width() * xScale;
            const qreal currentHeight = text ? size.height() : size.height() * yScale;
            const qreal width = geometry.value("width").toDouble(currentWidth);
            const qreal height = geometry.value("height").toDouble(currentHeight);
            if (!validSize(width) || !validSize(height) || !validSize(size.width()) || !validSize(size.height()))
            {
                errorCode = "INVALID_ARGUMENT";
                errorMessage = "Object dimensions must be positive.";
                return false;
            }
            if (text)
            {
                validated.size = {width, height};
            }
            else if (geometry.contains("width") || geometry.contains("height"))
            {
                sceneTransform = QTransform::fromScale(width / currentWidth, height / currentHeight) * sceneTransform;
            }
            const QPointF origin = sceneTransform.map(QPointF());
            sceneTransform *= QTransform::fromTranslate(geometry.value("x").toDouble(origin.x()) - origin.x(),
                                                        geometry.value("y").toDouble(origin.y()) - origin.y());
        }
        const bool parentInvertible = !item->parentItem() || item->parentItem()->sceneTransform().isInvertible();
        if (!parentInvertible || (applyTransform && !validSceneTransform(sceneTransform)))
        {
            errorCode = "INVALID_ARGUMENT";
            errorMessage = "The resulting transform must be bounded, affine and invertible.";
            return false;
        }

        prepared.apply = [item, shape, text, changes, style, validated, resolvedRuns, sceneTransform, applyTransform](const UndoPusher& pushUndo)
        {
            const bool hasHiddenOnDisplay = changes.contains("hiddenOnDisplay");
            const bool hideOnDisplay = hasHiddenOnDisplay && changes.value("hiddenOnDisplay").toBool();
            const int targetLayer = hideOnDisplay ? UBItemLayerType::Control : UBItemLayerType::Object;
            if (hasHiddenOnDisplay && !changes.contains("geometry") && !changes.contains("style")
                && !changes.contains("text") && !changes.contains("runs") && matchesDisplayVisibility(item, targetLayer))
            {
                return;
            }
            UBGraphicsItemEditUndoCommand::State before(item);
            UBGraphicsItemEditUndoCommand::State after(item);
            if (shape)
            {
                after.shape = validated.shape;
            }
            if (text)
            {
                after.font = validated.font;
                after.color = validated.color;
                after.darkColor = validated.darkColor;
                after.lightColor = validated.lightColor;
                after.size = validated.size;
            }
            if (applyTransform)
            {
                bool parentInvertible = true;
                const auto parentInverse = item->parentItem()
                    ? item->parentItem()->sceneTransform().inverted(&parentInvertible)
                    : QTransform();
                // Normalize for Qt's local * parent scene composition.
                const QTransform normalizedSceneTransform = item->parentItem()
                    ? item->parentItem()->sceneTransform() * sceneTransform * parentInverse
                    : sceneTransform;
                after.position = {};
                after.origin = {};
                after.rotation = 0;
                after.scale = 1;
                after.transform = parentInverse * normalizedSceneTransform;
            }
            bool textEdited = false;
            if (text && (changes.contains("text") || changes.contains("runs") || changes.contains("style")))
            {
                // One QTextDocument edit block preserves earlier native typing history.
                QSignalBlocker block(text);
                const int previousSteps = text->document()->availableUndoSteps();
                QTextCursor cursor(text->document());
                cursor.beginEditBlock();
                cursor.select(QTextCursor::Document);
                if (changes.contains("runs"))
                {
                    cursor.removeSelectedText();
                    for (const auto& run : resolvedRuns)
                    {
                        QTextCharFormat format;
                        format.setFont(run.font);
                        format.setForeground(run.color);
                        cursor.insertText(run.text, format);
                    }
                }
                else
                {
                    if (changes.contains("text"))
                    {
                        cursor.insertText(changes.value("text").toString());
                    }
                    cursor.select(QTextCursor::Document);
                    QJsonObject characterStyle = style;
                    characterStyle.remove("align");
                    // Changing only the alignment or specific keys preserves unrelated per-run formatting.
                    if (!characterStyle.isEmpty())
                    {
                        cursor.mergeCharFormat(partialTextCharFormat(characterStyle, after.font, after.color));
                    }
                }
                if (style.contains("align"))
                {
                    cursor.select(QTextCursor::Document);
                    QTextBlockFormat format;
                    format.setAlignment(UBAPIValue::alignment(style.value("align").toString()));
                    cursor.mergeBlockFormat(format);
                }
                cursor.endEditBlock();
                textEdited = text->document()->availableUndoSteps() > previousSteps;
            }
            if (hasHiddenOnDisplay)
            {
                setHideWhenSelectedRecurs(item, false);
                if (auto* delegate = UBGraphicsItem::Delegate(item))
                {
                    delegate->showHide(!hideOnDisplay);
                }
            }
            after.apply(item);
            pushUndo(new UBGraphicsItemEditUndoCommand(item, before, textEdited));
        };
        return true;
    }

    // Mirrors the selection of UBGraphicsScene::clearContent, which keeps protected items.
    bool clearable(const UBGraphicsScene& scene, QGraphicsItem* item, UBGraphicsScene::clearCase scope)
    {
        if (!UBGraphicsItem::Delegate(item) || UBGraphicsItem::isProtected(item))
        {
            return false;
        }
        const bool strokes = item->type() == UBGraphicsStrokesGroup::Type;
        if (scope == UBGraphicsScene::clearAnnotations)
        {
            return strokes;
        }
        const bool group = item->type() == UBGraphicsGroupContainerItem::Type;
        return !group && !scene.isBackgroundObject(item) && (scope != UBGraphicsScene::clearItems || !strokes);
    }
}

std::unique_ptr<QGraphicsItem> UBOpenBoardAPI::buildTextItem(const QJsonObject& parameters,
                                                             QString& errorCode, QString& errorMessage) const
{
    errorCode.clear();
    errorMessage.clear();
    const bool hasText = parameters.contains("text");
    const bool hasRuns = parameters.contains("runs");
    if (hasText == hasRuns)
    {
        errorCode = "INVALID_ARGUMENT";
        errorMessage = "Supply either text or runs, not both.";
        return {};
    }
    const auto geometry = parameters.value("geometry").toObject();
    QFont font("Sans Serif", 24);
    QColor color(Qt::black);
    if (!validSize(geometry.value("width").toDouble()) || !validSize(geometry.value("height").toDouble())
        || !textStyle(parameters.value("style").toObject(), font, color))
    {
        errorCode = "INVALID_ARGUMENT";
        errorMessage = "Text needs a positive frame and a valid font and color.";
        return {};
    }
    QList<ResolvedTextRun> resolvedRuns;
    if (hasRuns && !parseTextRuns(parameters.value("runs").toArray(), font, color, resolvedRuns))
    {
        errorCode = "INVALID_ARGUMENT";
        errorMessage = "Each text run must have a valid font and color.";
        return {};
    }
    auto item = std::make_unique<UBGraphicsTextItem>();
    item->setFont(font);
    item->setDefaultTextColor(color);
    item->setColorOnDarkBackground(color);
    item->setColorOnLightBackground(color);
    if (hasRuns)
    {
        QTextCursor cursor(item->document());
        for (const auto& run : resolvedRuns)
        {
            QTextCharFormat format;
            format.setFont(run.font);
            format.setForeground(run.color);
            cursor.insertText(run.text, format);
        }
    }
    else
    {
        item->setPlainText(parameters.value("text").toString());
    }
    const QString align = parameters.value("style").toObject().value("align").toString();
    if (!align.isEmpty())
    {
        // A block format is kept in the persisted HTML, unlike a default text option.
        QTextBlockFormat format;
        format.setAlignment(UBAPIValue::alignment(align));
        QTextCursor cursor(item->document());
        cursor.select(QTextCursor::Document);
        cursor.mergeBlockFormat(format);
    }
    item->document()->clearUndoRedoStacks();
    item->setTextWidth(geometry.value("width").toDouble());
    item->setTextHeight(geometry.value("height").toDouble());
    item->setPos(geometry.value("x").toDouble(), geometry.value("y").toDouble());
    item->setFlag(QGraphicsItem::ItemIsMovable, true);
    return item;
}

bool UBOpenBoardAPI::canUnlock() const
{
    return UBAPIProfiles::Internal.testFlag(hostProfile());
}

QGraphicsItem* UBOpenBoardAPI::requireObject(const QString& id, const std::shared_ptr<UBGraphicsScene>& scene,
                                           const QString& objectId, bool protectedAllowed)
{
    const QUuid uuid(objectId);
    if (uuid.isNull())
    {
        fail(id, "INVALID_ARGUMENT", "The object identity is invalid.");
        return nullptr;
    }
    auto* item = scene->itemForUuid(uuid);
    const auto objects = UBAPIObjectObserver::capture(*scene).objects;
    if (!objects.contains(uuid.toString(QUuid::WithoutBraces)))
        fail(id, "NOT_FOUND", "The object does not exist on the requested page.");
    else if (!item)
        fail(id, "UNSUPPORTED", "This logical object must be edited through its native stroke group.");
    else if (!protectedAllowed && UBGraphicsItem::isProtected(item))
        fail(id, "PROTECTED_CONTENT", "The object or its group is protected.");
    else
        return item;
    return nullptr;
}

void UBOpenBoardAPI::registerObjectEdits()
{
    using namespace UBAPIValue;
    const QJsonObject target{{"documentId", string()}, {"pageId", string()}, {"objectId", string()}};
    QJsonObject duplicateTarget = target;
    duplicateTarget.insert("offset", objectSchema({{"x", number()}, {"y", number()}}, {"x", "y"}));
    for (const auto& command : {QString("removeObject"), QString("duplicateObject")})
    {
        const QJsonObject schema = command == "duplicateObject"
            ? objectSchema(duplicateTarget, {"documentId", "pageId", "objectId"})
            : objectSchema(target, {"documentId", "pageId", "objectId"});
        registerCommand(command, schema,
            [this, command](const QString& id, const QJsonObject& parameters)
        {
            QPointF offset;
            if (command == "duplicateObject" && !validOffset(parameters, offset))
            {
                fail(id, "INVALID_ARGUMENT", "offset coordinates must be finite and bounded.");
                return;
            }
            const auto scene = requireScene(id, parameters.value("documentId").toString(), parameters.value("pageId").toString(), true);
            if (!scene) return;
            if (editStroke(command, id, parameters, scene)) return;
            auto* item = requireObject(id, scene, parameters.value("objectId").toString());
            if (!item) return;
            QPointer<UBOpenBoardAPI> guard(this);
            QJsonObject result;
            {
                UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
                if (command == "removeObject")
                {
                    result.insert("objectId", dynamic_cast<UBItem*>(item)->uuid().toString(QUuid::WithoutBraces));
                    auto* delegate = UBGraphicsItem::Delegate(item);
                    if (!delegate) { fail(id, "UNSUPPORTED", "The native object cannot be removed."); return; }
                    delegate->remove(scene->isURStackIsEnabled());
                    scene->updateSelectionFrame();
                }
                else
                {
                    std::unique_ptr<UBItem> copy(UBItem::clone(dynamic_cast<UBItem*>(item), UBItem::ClonePurpose::Duplicate));
                    auto* graphics = dynamic_cast<QGraphicsItem*>(copy.get());
                    if (!graphics)
                    {
                        fail(id, "UNSUPPORTED", "The native object cannot be duplicated.");
                        return;
                    }
                    // A duplicate is independent of its source group; offset translates in scene coordinates.
                    graphics->setTransformOriginPoint({});
                    graphics->setRotation(0);
                    graphics->setScale(1);
                    graphics->setPos(0, 0);
                    graphics->setTransform(item->sceneTransform() * QTransform::fromTranslate(offset.x(), offset.y()));
                    graphics->setOpacity(item->effectiveOpacity());
                    graphics->setSelected(false);
                    scene->addContentItem(graphics);
                    if (scene->tools().contains(item)) scene->registerTool(graphics);
                    copy.release();
                    result.insert("object", descriptor(*scene, graphics, canUnlock()));
                }
            }
            if (guard && !isClosed())
            {
                result.insert("sequence", static_cast<double>(mSequence));
                finish(id, result);
            }
        }, UBAPIProfiles::Board);
    }

    registerCommand("addText", objectSchema({{"documentId", string()}, {"pageId", string()},
        {"text", string()}, {"runs", textRunsSchema()},
        {"geometry", frameSchema()}, {"style", textStyleSchema()}}, {"documentId", "pageId", "geometry"}),
        [this](const QString& id, const QJsonObject& parameters)
    {
        QString errorCode;
        QString errorMessage;
        auto item = buildTextItem(parameters, errorCode, errorMessage);
        if (!item)
        {
            fail(id, errorCode, errorMessage);
            return;
        }
        const auto scene = requireScene(id, parameters.value("documentId").toString(), parameters.value("pageId").toString(), true);
        if (!scene) return;
        QPointer<UBOpenBoardAPI> guard(this);
        QJsonObject created;
        {
            UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
            auto* graphics = item.release();
            scene->addContentItem(graphics);
            created = descriptor(*scene, graphics, canUnlock());
        }
        if (guard && !isClosed())
            finish(id, QJsonObject{{"object", created}, {"sequence", static_cast<double>(mSequence)}});
    }, UBAPIProfiles::Board);

    QJsonObject editTarget = target;
    editTarget.insert("changes", QJsonObject{{"type", "object"}, {"additionalProperties", true}});
    registerCommand("updateObject", objectSchema(editTarget, {"documentId", "pageId", "objectId", "changes"}),
        [this](const QString& id, const QJsonObject& parameters)
    {
        const auto scene = requireScene(id, parameters.value("documentId").toString(),
                                        parameters.value("pageId").toString(), true);
        if (!scene)
        {
            return;
        }
        const QUuid uuid(parameters.value("objectId").toString());
        if (uuid.isNull())
        {
            fail(id, "INVALID_ARGUMENT", "The object identity is invalid.");
            return;
        }
        if (editStroke("updateObject", id, parameters, scene))
        {
            return;
        }
        const auto snapshot = UBAPIObjectObserver::capture(*scene, canUnlock());
        PreparedItemUpdate prepared;
        QString errorCode;
        QString errorMessage;
        if (!prepareItemUpdate(scene, snapshot, uuid, parameters.value("changes").toObject(), canUnlock(),
                               prepared, errorCode, errorMessage))
        {
            fail(id, errorCode, errorMessage);
            return;
        }
        QPointer<UBOpenBoardAPI> guard(this);
        QJsonObject updated;
        {
            UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
            const bool useUndo = scene->isURStackIsEnabled();
            prepared.apply([useUndo](QUndoCommand* command)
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
            updated = descriptor(*scene, prepared.item, canUnlock());
        }
        if (guard && !isClosed())
        {
            finish(id, QJsonObject{{"object", updated}, {"sequence", static_cast<double>(mSequence)}});
        }
    }, UBAPIProfiles::Board);

    const QJsonObject updateEntrySchema = objectSchema({
        {"objectId", string()},
        {"changes", QJsonObject{{"type", "object"}, {"additionalProperties", true}}}
    }, {"objectId", "changes"});
    registerCommand("updateObjects", objectSchema({
        {"documentId", string()},
        {"pageId", string()},
        {"updates", QJsonObject{{"type", "array"}, {"items", updateEntrySchema},
                                {"minItems", 1}, {"maxItems", MaximumBatchItems}}}
    }, {"documentId", "pageId", "updates"}),
        [this](const QString& id, const QJsonObject& parameters)
    {
        const auto scene = requireScene(id, parameters.value("documentId").toString(),
                                        parameters.value("pageId").toString(), true);
        if (!scene)
        {
            return;
        }
        const auto snapshot = UBAPIObjectObserver::capture(*scene, canUnlock());
        const QJsonArray updates = parameters.value("updates").toArray();
        struct BatchEntry
        {
            QString canonicalId;
            QGraphicsItem* item = nullptr;
            QList<QGraphicsItem*> strokeItems;
            bool isLock = false;
            std::function<void(const UndoPusher&)> apply;
        };
        QList<BatchEntry> planned;
        planned.reserve(updates.size());
        QSet<QUuid> seen;
        QSet<QGraphicsItem*> lockingAncestors;
        QGraphicsItem* newBackgroundTarget = nullptr;
        for (const auto& entryValue : updates)
        {
            const QJsonObject entry = entryValue.toObject();
            const QUuid uuid(entry.value("objectId").toString());
            if (uuid.isNull() || seen.contains(uuid))
            {
                fail(id, "INVALID_ARGUMENT", "The object identities must be valid and distinct.");
                return;
            }
            seen.insert(uuid);
            const QString canonical = uuid.toString(QUuid::WithoutBraces);
            const QJsonObject changes = entry.value("changes").toObject();

            std::function<void(const UndoPusher&)> strokeApply;
            QString errorCode;
            QString errorMessage;
            if (prepareStrokeUpdate(scene, uuid, changes, strokeApply, errorCode, errorMessage))
            {
                if (!errorCode.isEmpty())
                {
                    fail(id, errorCode, errorMessage);
                    return;
                }
                QList<QGraphicsItem*> polygons;
                for (auto* candidate : scene->items(Qt::AscendingOrder))
                {
                    if (auto* polygon = dynamic_cast<UBGraphicsPolygonItem*>(candidate))
                    {
                        if (polygon->stroke() && polygon->stroke()->uuid() == uuid)
                        {
                            polygons.append(polygon);
                        }
                    }
                }
                planned.append({canonical, nullptr, polygons, false, std::move(strokeApply)});
                continue;
            }

            PreparedItemUpdate itemUpdate;
            if (!prepareItemUpdate(scene, snapshot, uuid, changes, canUnlock(),
                                   itemUpdate, errorCode, errorMessage))
            {
                fail(id, errorCode, errorMessage);
                return;
            }
            if (itemUpdate.lockingChanged)
            {
                lockingAncestors.insert(itemUpdate.item);
            }
            if (itemUpdate.settingBackground)
            {
                if (newBackgroundTarget)
                {
                    fail(id, "INVALID_ARGUMENT", "At most one object can be set as the page background in a batch.");
                    return;
                }
                newBackgroundTarget = itemUpdate.item;
            }
            planned.append({canonical, itemUpdate.item, {}, itemUpdate.isLock, std::move(itemUpdate.apply)});
        }
        // Reject conflicting background replacement + edit of the current background before mutating.
        if (newBackgroundTarget)
        {
            if (auto* existingBackground = scene->backgroundObject())
            {
                for (const auto& entry : planned)
                {
                    if (entry.item == existingBackground && entry.item != newBackgroundTarget)
                    {
                        fail(id, "INVALID_ARGUMENT", "Cannot replace and edit the current page background in the same batch.");
                        return;
                    }
                }
            }
        }
        // Reject conflicting group-lock + member edits before applying any change.
        if (!lockingAncestors.isEmpty())
        {
            for (const auto& entry : planned)
            {
                const QGraphicsItem* anchor = entry.item
                    ? entry.item
                    : (entry.strokeItems.isEmpty() ? nullptr : entry.strokeItems.first());
                if (hasAncestorIn(anchor, lockingAncestors))
                {
                    if (entry.isLock)
                    {
                        fail(id, "INVALID_ARGUMENT", "Cannot change the lock of a group and its member in the same batch.");
                    }
                    else
                    {
                        fail(id, "PROTECTED_CONTENT", "Cannot edit an object whose group is locked in the same batch.");
                    }
                    return;
                }
            }
        }

        QPointer<UBOpenBoardAPI> guard(this);
        QJsonArray updatedObjects;
        {
            UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
            const bool useUndo = scene->isURStackIsEnabled();
            bool macroOpen = false;
            const UndoPusher pushUndo = [useUndo, &macroOpen](QUndoCommand* command)
            {
                if (!useUndo)
                {
                    delete command;
                    return;
                }
                if (!macroOpen)
                {
                    UBApplication::undoStack->beginMacro(UBSettings::undoCommandTransactionName);
                    macroOpen = true;
                }
                UBApplication::undoStack->push(command);
            };
            for (const auto& entry : planned)
            {
                entry.apply(pushUndo);
            }
            if (macroOpen)
            {
                UBApplication::undoStack->endMacro();
            }
            const auto after = UBAPIObjectObserver::capture(*scene, canUnlock());
            for (const auto& entry : planned)
            {
                updatedObjects.append(after.objects.value(entry.canonicalId));
            }
        }
        if (guard && !isClosed())
        {
            finish(id, QJsonObject{{"objects", updatedObjects}, {"sequence", static_cast<double>(mSequence)}});
        }
    }, UBAPIProfiles::Board);

    registerCommand("removeObjects", objectSchema({
        {"documentId", string()},
        {"pageId", string()},
        {"objectIds", QJsonObject{{"type", "array"}, {"items", string()},
                                  {"minItems", 1}, {"maxItems", MaximumBatchItems}}}
    }, {"documentId", "pageId", "objectIds"}),
        [this](const QString& id, const QJsonObject& parameters)
    {
        const auto scene = requireScene(id, parameters.value("documentId").toString(),
                                        parameters.value("pageId").toString(), true);
        if (!scene)
        {
            return;
        }
        const auto snapshot = UBAPIObjectObserver::capture(*scene, canUnlock());
        const QJsonArray requested = parameters.value("objectIds").toArray();
        struct RemovalTarget
        {
            QString canonicalId;
            QGraphicsItem* item = nullptr;
            QList<QGraphicsItem*> polygons;
        };
        QList<RemovalTarget> targets;
        targets.reserve(requested.size());
        QSet<QUuid> seen;
        QSet<QGraphicsItem*> removingItems;
        for (const auto& value : requested)
        {
            const QUuid uuid(value.toString());
            if (uuid.isNull() || seen.contains(uuid))
            {
                fail(id, "INVALID_ARGUMENT", "The object identities must be valid and distinct.");
                return;
            }
            seen.insert(uuid);
            const QString canonical = uuid.toString(QUuid::WithoutBraces);

            QList<QGraphicsItem*> polygons;
            QString errorCode;
            QString errorMessage;
            if (prepareStrokeRemoval(scene, uuid, polygons, errorCode, errorMessage))
            {
                if (!errorCode.isEmpty())
                {
                    fail(id, errorCode, errorMessage);
                    return;
                }
                targets.append({canonical, nullptr, std::move(polygons)});
                continue;
            }

            if (!snapshot.objects.contains(canonical))
            {
                fail(id, "NOT_FOUND", "The object does not exist on the requested page.");
                return;
            }
            auto* item = scene->itemForUuid(uuid);
            if (!item)
            {
                fail(id, "UNSUPPORTED", "This logical object must be edited through its native stroke group.");
                return;
            }
            if (UBGraphicsItem::isProtected(item))
            {
                fail(id, "PROTECTED_CONTENT", "The object or its group is protected.");
                return;
            }
            if (!UBGraphicsItem::Delegate(item))
            {
                fail(id, "UNSUPPORTED", "The native object cannot be removed.");
                return;
            }
            removingItems.insert(item);
            targets.append({canonical, item, {}});
        }

        QPointer<UBOpenBoardAPI> guard(this);
        QJsonArray removedIds;
        {
            UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
            const bool useUndo = scene->isURStackIsEnabled();
            if (useUndo)
            {
                UBApplication::undoStack->beginMacro(UBSettings::undoCommandTransactionName);
            }
            for (const auto& entry : targets)
            {
                removedIds.append(entry.canonicalId);
                if (entry.item)
                {
                    // Removing a group removes its members with it; keep them attached for undo.
                    if (hasAncestorIn(entry.item, removingItems) || entry.item->scene() != scene.get())
                    {
                        continue;
                    }
                    UBGraphicsItem::Delegate(entry.item)->remove(useUndo);
                }
                else
                {
                    if (!entry.polygons.isEmpty() && hasAncestorIn(entry.polygons.first(), removingItems))
                    {
                        continue;
                    }
                    removeStrokePolygons(scene, entry.polygons);
                }
            }
            if (useUndo)
            {
                UBApplication::undoStack->endMacro();
            }
            scene->updateSelectionFrame();
        }
        if (guard && !isClosed())
        {
            finish(id, QJsonObject{{"objectIds", removedIds}, {"sequence", static_cast<double>(mSequence)}});
        }
    }, UBAPIProfiles::Board);

    registerCommand("setSelection", objectSchema({
        {"documentId", string()},
        {"pageId", string()},
        {"objectIds", QJsonObject{{"type", "array"}, {"items", string()}, {"maxItems", MaximumSelectionItems}}}
    }, {"documentId", "pageId", "objectIds"}),
        [this](const QString& id, const QJsonObject& parameters)
    {
        const auto scene = requireScene(id, parameters.value("documentId").toString(),
                                        parameters.value("pageId").toString(), true);
        if (!scene)
        {
            return;
        }
        const auto snapshot = UBAPIObjectObserver::capture(*scene, canUnlock());
        QHash<QUuid, QSet<UBGraphicsStrokesGroup*>> strokeGroups;
        QHash<UBGraphicsStrokesGroup*, QSet<QUuid>> groupStrokes;
        collectStrokeGroups(*scene, strokeGroups, groupStrokes);

        const QJsonArray requested = parameters.value("objectIds").toArray();
        QSet<QUuid> seen;
        QList<QGraphicsItem*> targets;
        QList<UBGraphicsStrokesGroup*> requestedStrokeGroups;
        QSet<UBGraphicsStrokesGroup*> seenStrokeGroups;
        for (const auto& value : requested)
        {
            const QUuid uuid(value.toString());
            if (uuid.isNull() || seen.contains(uuid))
            {
                fail(id, "INVALID_ARGUMENT", "The object identities must be valid and distinct.");
                return;
            }
            seen.insert(uuid);
            const QString canonical = uuid.toString(QUuid::WithoutBraces);
            if (!snapshot.objects.contains(canonical))
            {
                fail(id, "NOT_FOUND", "The object does not exist on the requested page.");
                return;
            }
            if (auto* item = scene->itemForUuid(uuid))
            {
                if (!item->flags().testFlag(QGraphicsItem::ItemIsSelectable))
                {
                    fail(id, "UNSUPPORTED", "This object cannot be selected.");
                    return;
                }
                targets.append(item);
            }
            else if (strokeGroups.contains(uuid))
            {
                const auto& groups = strokeGroups.value(uuid);
                UBGraphicsStrokesGroup* group = groups.size() == 1 ? *groups.cbegin() : nullptr;
                if (!group || !group->flags().testFlag(QGraphicsItem::ItemIsSelectable))
                {
                    fail(id, "UNSUPPORTED", "This stroke cannot be selected on its own.");
                    return;
                }
                if (!seenStrokeGroups.contains(group))
                {
                    seenStrokeGroups.insert(group);
                    requestedStrokeGroups.append(group);
                }
            }
            else
            {
                fail(id, "UNSUPPORTED", "This object cannot be selected.");
                return;
            }
        }
        for (auto* group : requestedStrokeGroups)
        {
            for (const QUuid& strokeId : groupStrokes.value(group))
            {
                if (!seen.contains(strokeId))
                {
                    fail(id, "UNSUPPORTED", "Grouped strokes must be selected together.");
                    return;
                }
            }
            targets.append(group);
        }

        QPointer<UBOpenBoardAPI> guard(this);
        QPointer<UBAPIObjectObserver> observer = observeScene(scene);
        {
            UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
            scene->deselectAllItems();
            for (auto* targetItem : targets)
            {
                targetItem->setSelected(true);
            }
            scene->updateSelectionFrame();
        }
        if (guard && !isClosed())
        {
            QJsonArray selected;
            if (observer && observer->snapshot().error.isEmpty())
            {
                selected = observer->selection();
            }
            finish(id, QJsonObject{{"objectIds", selected}, {"sequence", static_cast<double>(mSequence)}});
        }
    }, UBAPIProfiles::Board);

    registerCommand("clearPage", objectSchema({{"documentId", string()}, {"pageId", string()},
                                               {"scope", enumeration({"all", "annotations", "objects"})}},
                                              {"documentId", "pageId", "scope"}),
        [this](const QString& id, const QJsonObject& parameters)
    {
        const QString scopeName = parameters.value("scope").toString();
        const auto scope = scopeName == "annotations" ? UBGraphicsScene::clearAnnotations
            : scopeName == "objects" ? UBGraphicsScene::clearItems : UBGraphicsScene::clearItemsAndAnnotations;
        const auto scene = requireScene(id, parameters.value("documentId").toString(),
                                        parameters.value("pageId").toString(), true);
        if (!scene)
        {
            return;
        }
        const auto items = scene->items();
        // clearContent records a history step even when it removes nothing.
        const bool removable = std::any_of(items.cbegin(), items.cend(), [&scene, scope](QGraphicsItem* item)
        {
            return clearable(*scene, item, scope);
        });
        QJsonArray removedIds;
        if (removable)
        {
            const auto before = UBAPIObjectObserver::capture(*scene, canUnlock()).order;
            QPointer<UBOpenBoardAPI> guard(this);
            {
                UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
                scene->clearContent(scope);
                scene->updateSelectionFrame();
            }
            if (!guard || isClosed())
            {
                return;
            }
            const auto after = UBAPIObjectObserver::capture(*scene, canUnlock()).objects;
            for (const QString& objectId : before)
            {
                if (!after.contains(objectId))
                {
                    removedIds.append(objectId);
                }
            }
        }
        finish(id, QJsonObject{{"objectIds", removedIds}, {"sequence", static_cast<double>(mSequence)}});
    }, UBAPIProfiles::Internal);

    registerCommand("groupObjects", objectSchema({
        {"documentId", string()},
        {"pageId", string()},
        {"objectIds", QJsonObject{{"type", "array"}, {"items", string()},
                                  {"minItems", 2}, {"maxItems", MaximumBatchItems}}}
    }, {"documentId", "pageId", "objectIds"}),
        [this](const QString& id, const QJsonObject& parameters)
    {
        const auto scene = requireScene(id, parameters.value("documentId").toString(),
                                        parameters.value("pageId").toString(), true);
        if (!scene)
        {
            return;
        }
        const auto snapshot = UBAPIObjectObserver::capture(*scene, canUnlock());
        QHash<QUuid, QSet<UBGraphicsStrokesGroup*>> strokeGroups;
        QHash<UBGraphicsStrokesGroup*, QSet<QUuid>> groupStrokes;
        collectStrokeGroups(*scene, strokeGroups, groupStrokes);

        const QJsonArray requested = parameters.value("objectIds").toArray();
        QSet<QUuid> seen;
        QList<QGraphicsItem*> targets;
        QList<UBGraphicsStrokesGroup*> requestedStrokeGroups;
        QSet<UBGraphicsStrokesGroup*> seenStrokeGroups;
        for (const auto& value : requested)
        {
            const QUuid uuid(value.toString());
            if (uuid.isNull() || seen.contains(uuid))
            {
                fail(id, "INVALID_ARGUMENT", "The object identities must be valid and distinct.");
                return;
            }
            seen.insert(uuid);
            const QString canonical = uuid.toString(QUuid::WithoutBraces);
            if (!snapshot.objects.contains(canonical))
            {
                fail(id, "NOT_FOUND", "The object does not exist on the requested page.");
                return;
            }
            if (auto* item = scene->itemForUuid(uuid))
            {
                if (UBGraphicsItem::isProtected(item))
                {
                    fail(id, "PROTECTED_CONTENT", "The object or its group is protected.");
                    return;
                }
                if (item->parentItem())
                {
                    fail(id, "UNSUPPORTED", "Grouped objects must be ungrouped before regrouping.");
                    return;
                }
                if (item->type() == UBGraphicsGroupContainerItem::Type)
                {
                    fail(id, "UNSUPPORTED", "Existing groups must be ungrouped before regrouping.");
                    return;
                }
                if (!UBGraphicsItem::Delegate(item) || item->type() == UBGraphicsItemType::PDFItemType)
                {
                    fail(id, "UNSUPPORTED", "This object cannot be grouped.");
                    return;
                }
                targets.append(item);
            }
            else if (strokeGroups.contains(uuid))
            {
                const auto& groups = strokeGroups.value(uuid);
                UBGraphicsStrokesGroup* group = groups.size() == 1 ? *groups.cbegin() : nullptr;
                if (!group || !UBGraphicsItem::Delegate(group))
                {
                    fail(id, "UNSUPPORTED", "This stroke cannot be grouped.");
                    return;
                }
                if (UBGraphicsItem::isProtected(group))
                {
                    fail(id, "PROTECTED_CONTENT", "The object or its group is protected.");
                    return;
                }
                if (group->parentItem())
                {
                    fail(id, "UNSUPPORTED", "Grouped objects must be ungrouped before regrouping.");
                    return;
                }
                if (!seenStrokeGroups.contains(group))
                {
                    seenStrokeGroups.insert(group);
                    requestedStrokeGroups.append(group);
                }
            }
            else
            {
                fail(id, "UNSUPPORTED", "This object cannot be grouped.");
                return;
            }
        }
        for (auto* group : requestedStrokeGroups)
        {
            for (const QUuid& strokeId : groupStrokes.value(group))
            {
                if (!seen.contains(strokeId))
                {
                    fail(id, "UNSUPPORTED", "Strokes sharing a native stroke group must be grouped together.");
                    return;
                }
            }
            targets.append(group);
        }
        // UBSvgSubsetAdaptor auto-destroys single-child groups on reload.
        if (targets.size() < 2)
        {
            fail(id, "UNSUPPORTED", "At least two distinct top-level objects are required to create a group.");
            return;
        }
        QHash<const QGraphicsItem*, int> stackingRank;
        const auto ascending = scene->items(Qt::AscendingOrder);
        for (int index = 0; index < ascending.size(); ++index)
        {
            stackingRank.insert(ascending.at(index), index);
        }
        std::stable_sort(targets.begin(), targets.end(),
                         [&stackingRank](const QGraphicsItem* left, const QGraphicsItem* right)
        {
            return stackingRank.value(left, -1) < stackingRank.value(right, -1);
        });

        QPointer<UBOpenBoardAPI> guard(this);
        QJsonObject created;
        {
            UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
            auto* group = scene->createGroup(targets);
            scene->updateSelectionFrame();
            created = descriptor(*scene, group, canUnlock());
        }
        if (guard && !isClosed())
        {
            finish(id, QJsonObject{{"object", created}, {"sequence", static_cast<double>(mSequence)}});
        }
    }, UBAPIProfiles::Board);

    registerCommand("ungroupObject", objectSchema(target, {"documentId", "pageId", "objectId"}),
        [this](const QString& id, const QJsonObject& parameters)
    {
        const auto scene = requireScene(id, parameters.value("documentId").toString(),
                                        parameters.value("pageId").toString(), true);
        if (!scene)
        {
            return;
        }
        const QUuid uuid(parameters.value("objectId").toString());
        if (uuid.isNull())
        {
            fail(id, "INVALID_ARGUMENT", "The object identity is invalid.");
            return;
        }
        const auto snapshot = UBAPIObjectObserver::capture(*scene, canUnlock());
        const QString canonical = uuid.toString(QUuid::WithoutBraces);
        if (!snapshot.objects.contains(canonical))
        {
            fail(id, "NOT_FOUND", "The object does not exist on the requested page.");
            return;
        }
        auto* group = dynamic_cast<UBGraphicsGroupContainerItem*>(scene->itemForUuid(uuid));
        if (!group)
        {
            fail(id, "UNSUPPORTED", "Only group objects can be ungrouped.");
            return;
        }
        if (UBGraphicsItem::isProtected(group))
        {
            fail(id, "PROTECTED_CONTENT", "The group or one of its members is protected.");
            return;
        }
        const QJsonArray childIds = snapshot.objects.value(canonical).value("childIds").toArray();

        QPointer<UBOpenBoardAPI> guard(this);
        QJsonArray releasedIds;
        QJsonArray releasedObjects;
        {
            UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
            group->setSelected(false);
            group->destroy(scene->isURStackIsEnabled());
            scene->setModified(true);
            scene->updateSelectionFrame();
            const auto after = UBAPIObjectObserver::capture(*scene, canUnlock());
            for (const auto& childValue : childIds)
            {
                const QString childId = childValue.toString();
                if (after.objects.contains(childId))
                {
                    releasedIds.append(childId);
                    releasedObjects.append(after.objects.value(childId));
                }
            }
        }
        if (guard && !isClosed())
        {
            finish(id, QJsonObject{{"objectIds", releasedIds}, {"objects", releasedObjects},
                                   {"sequence", static_cast<double>(mSequence)}});
        }
    }, UBAPIProfiles::Board);
}
