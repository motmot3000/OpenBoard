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
#include "domain/UBGraphicsTextItem.h"
#include "domain/UBSceneContentChange.h"

#include <QSignalBlocker>
#include <QTextBlockFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QUndoStack>
#include <algorithm>
#include <cmath>

namespace
{
    bool validSize(qreal value) { return std::isfinite(value) && value > 0 && value <= 1000000; }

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
        if (style.contains("color")) color = UBAPIValue::color(style.value("color"));
        return color.isValid();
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
    for (const auto& command : {QString("removeObject"), QString("duplicateObject")})
        registerCommand(command, objectSchema(target, {"documentId", "pageId", "objectId"}),
            [this, command](const QString& id, const QJsonObject& parameters)
        {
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
                    // A duplicate is independent of its source group but keeps the same scene placement.
                    graphics->setTransformOriginPoint({});
                    graphics->setRotation(0);
                    graphics->setScale(1);
                    graphics->setPos(0, 0);
                    graphics->setTransform(item->sceneTransform());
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

    registerCommand("addText", objectSchema({{"documentId", string()}, {"pageId", string()}, {"text", string()},
        {"geometry", frameSchema()}, {"style", textStyleSchema()}}, {"documentId", "pageId", "text", "geometry"}),
        [this](const QString& id, const QJsonObject& parameters)
    {
        const auto geometry = parameters.value("geometry").toObject();
        QFont font("Sans Serif", 24);
        QColor color(Qt::black);
        if (!validSize(geometry.value("width").toDouble()) || !validSize(geometry.value("height").toDouble()) ||
            !textStyle(parameters.value("style").toObject(), font, color))
        {
            fail(id, "INVALID_ARGUMENT", "Text needs a positive frame and a valid font and color.");
            return;
        }
        auto item = std::make_unique<UBGraphicsTextItem>();
        item->setFont(font);
        item->setDefaultTextColor(color);
        item->setColorOnDarkBackground(color);
        item->setColorOnLightBackground(color);
        item->setPlainText(parameters.value("text").toString());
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
        item->setTextWidth(geometry.value("width").toDouble());
        item->setTextHeight(geometry.value("height").toDouble());
        item->setPos(geometry.value("x").toDouble(), geometry.value("y").toDouble());
        item->setFlag(QGraphicsItem::ItemIsMovable, true);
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
        const auto scene = requireScene(id, parameters.value("documentId").toString(), parameters.value("pageId").toString(), true);
        if (!scene) return;
        if (editStroke("updateObject", id, parameters, scene)) return;
        const auto changes = parameters.value("changes").toObject();
        if (changes.contains("locked"))
        {
            if (changes.size() != 1 || !changes.value("locked").isBool())
            {
                fail(id, "INVALID_ARGUMENT", "locked takes a boolean, without other changes.");
                return;
            }
            const bool requested = changes.value("locked").toBool();
            if (!requested && !canUnlock())
            {
                fail(id, "PERMISSION_DENIED", "Only internal hosts can unlock objects.");
                return;
            }
            auto* item = requireObject(id, scene, parameters.value("objectId").toString(), true);
            if (!item)
            {
                return;
            }
            auto* delegate = UBGraphicsItem::Delegate(item);
            if (!delegate)
            {
                fail(id, "UNSUPPORTED", "This object cannot be locked.");
                return;
            }
            const bool changed = isLockedOrInLockedGroup(item) != requested;
            // Locking a group or a background would also overwrite locks that undo cannot give back.
            if (changed && requested && UBGraphicsItem::isProtected(item))
            {
                fail(id, "PROTECTED_CONTENT", "The object or its group is protected.");
                return;
            }
            if (changed && !requested && !UBAPIObjectObserver::isUnlockable(*item, *scene))
            {
                fail(id, "PROTECTED_CONTENT", "The object is locked through its group or lies in the page background.");
                return;
            }
            QPointer<UBOpenBoardAPI> guard(this);
            QJsonObject updated;
            {
                UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
                if (changed)
                {
                    UBGraphicsItemEditUndoCommand::State before(item);
                    delegate->lock(requested);
                    scene->setModified(true);
                    if (scene->isURStackIsEnabled())
                    {
                        UBApplication::undoStack->push(new UBGraphicsItemEditUndoCommand(item, before, false));
                    }
                }
                updated = descriptor(*scene, item, canUnlock());
            }
            if (guard && !isClosed())
            {
                finish(id, QJsonObject{{"object", updated}, {"sequence", static_cast<double>(mSequence)}});
            }
            return;
        }
        auto* item = requireObject(id, scene, parameters.value("objectId").toString());
        if (!item) return;
        auto* shape = dynamic_cast<UBGraphicsShapeItem*>(item);
        auto* text = dynamic_cast<UBGraphicsTextItem*>(item);
        if (changes.contains("zOrder"))
        {
            static const QStringList destinations{"front", "back", "forward", "backward"};
            const QString destination = changes.value("zOrder").toString();
            if (changes.size() != 1 || !destinations.contains(destination))
            {
                fail(id, "INVALID_ARGUMENT", "zOrder takes front, back, forward or backward, without other changes.");
                return;
            }
            auto siblings = stackedSiblings(*scene, item);
            const int from = siblings.indexOf(item);
            if (from < 0)
            {
                fail(id, "UNSUPPORTED", "This object has no native stacking layer.");
                return;
            }
            const int last = static_cast<int>(siblings.size()) - 1;
            const int to = destination == "front" ? last
                         : destination == "back" ? 0
                         : destination == "forward" ? std::min(from + 1, last)
                         : std::max(from - 1, 0);
            QPointer<UBOpenBoardAPI> guard(this);
            QJsonObject updated;
            {
                UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
                if (to != from)
                {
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
                    if (scene->isURStackIsEnabled())
                    {
                        UBApplication::undoStack->push(new UBGraphicsItemEditUndoCommand(touched, before));
                    }
                }
                updated = descriptor(*scene, item, canUnlock());
            }
            if (guard && !isClosed())
            {
                finish(id, QJsonObject{{"object", updated}, {"sequence", static_cast<double>(mSequence)}});
            }
            return;
        }
        QJsonObject geometryProperties{{"sceneTransform", QJsonObject{{"type", "array"}, {"items", number()},
            {"minItems", 9}, {"maxItems", 9}}}};
        const bool box = shape && (shape->definition().kind == UBGraphicsShapeItem::Kind::Rectangle ||
                                   shape->definition().kind == UBGraphicsShapeItem::Kind::Ellipse);
        const QStringList coordinates = shape && !box ? QStringList{"x1", "y1", "x2", "y2"}
                                                       : QStringList{"x", "y", "width", "height"};
        for (const auto& key : coordinates) geometryProperties.insert(key, number());
        QJsonObject properties{{"geometry", objectSchema(geometryProperties)}};
        if (shape)
        {
            QJsonObject style{{"outline", colorSchema()}, {"thickness", number()}};
            if (box) style.insert("fill", colorSchema());
            properties.insert("style", objectSchema(style));
        }
        if (text)
        {
            properties.insert("text", string());
            properties.insert("style", textStyleSchema());
        }
        for (auto it = changes.begin(); it != changes.end(); ++it)
        {
            if (!properties.contains(it.key()))
            {
                fail(id, "UNSUPPORTED", "This object does not support editing " + it.key() + '.');
                return;
            }
            if (it.value().isObject())
                for (const auto& key : it.value().toObject().keys())
                    if (!properties.value(it.key()).toObject().value("properties").toObject().contains(key))
                    {
                        fail(id, "UNSUPPORTED", "This object does not support " + it.key() + '.' + key + '.');
                        return;
                    }
        }
        if (changes.isEmpty() || !validate(changes, objectSchema(properties)) ||
            (!changes.contains("text") && changes.value("geometry").toObject().isEmpty() && changes.value("style").toObject().isEmpty()))
        {
            fail(id, "INVALID_ARGUMENT", "Provide a nonempty, typed set of editable properties.");
            return;
        }
        UBGraphicsItemEditUndoCommand::State before(item), after(item);
        const auto geometry = changes.value("geometry").toObject();
        const auto style = changes.value("style").toObject();
        if (shape)
        {
            qreal values[]{after.shape.first.x(), after.shape.first.y(), after.shape.second.x(), after.shape.second.y()};
            if (box) { values[2] -= values[0]; values[3] -= values[1]; }
            for (int index = 0; index < 4; ++index)
                if (geometry.contains(coordinates[index])) values[index] = geometry.value(coordinates[index]).toDouble();
            after.shape.first = {values[0], values[1]};
            after.shape.second = {values[2], values[3]};
            if (box) after.shape.second += after.shape.first;
            if (style.contains("outline")) after.shape.outline = UBAPIValue::color(style.value("outline"));
            if (style.contains("fill")) after.shape.fill = UBAPIValue::color(style.value("fill"));
            if (style.contains("thickness")) after.shape.thickness = style.value("thickness").toDouble();
            UBGraphicsShapeItem candidate;
            if (!candidate.setDefinition(after.shape))
            {
                fail(id, "INVALID_ARGUMENT", "The resulting shape geometry or style is invalid.");
                return;
            }
        }
        if (text && !textStyle(style, after.font, after.color))
        {
            fail(id, "INVALID_ARGUMENT", "The text style is invalid.");
            return;
        }
        if (text && style.contains("color")) after.darkColor = after.lightColor = after.color;
        QTransform sceneTransform = item->sceneTransform();
        if (geometry.contains("sceneTransform"))
        {
            const auto matrix = geometry.value("sceneTransform").toArray();
            sceneTransform = QTransform(matrix[0].toDouble(), matrix[1].toDouble(), matrix[2].toDouble(),
                matrix[3].toDouble(), matrix[4].toDouble(), matrix[5].toDouble(),
                matrix[6].toDouble(), matrix[7].toDouble(), matrix[8].toDouble());
        }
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
                fail(id, "INVALID_ARGUMENT", "Object dimensions must be positive.");
                return;
            }
            if (text) after.size = {width, height};
            else if (geometry.contains("width") || geometry.contains("height"))
                sceneTransform = QTransform::fromScale(width / currentWidth, height / currentHeight) * sceneTransform;
            const QPointF origin = sceneTransform.map(QPointF());
            sceneTransform *= QTransform::fromTranslate(geometry.value("x").toDouble(origin.x()) - origin.x(),
                                                        geometry.value("y").toDouble(origin.y()) - origin.y());
        }
        bool invertible = true;
        const auto parentInverse = item->parentItem() ? item->parentItem()->sceneTransform().inverted(&invertible) : QTransform();
        if (!invertible || !sceneTransform.isAffine() || !sceneTransform.isInvertible())
        {
            fail(id, "INVALID_ARGUMENT", "The scene transform must be affine and invertible.");
            return;
        }
        after.position = {};
        after.origin = {};
        after.rotation = 0;
        after.scale = 1;
        after.transform = sceneTransform * parentInverse;
        QPointer<UBOpenBoardAPI> guard(this);
        QJsonObject updated;
        {
            UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
            bool textEdited = false;
            if (text && (changes.contains("text") || changes.contains("style")))
            {
                // One QTextDocument edit block preserves earlier native typing history.
                QSignalBlocker block(text);
                const int previousSteps = text->document()->availableUndoSteps();
                QTextCursor cursor(text->document());
                cursor.beginEditBlock();
                cursor.select(QTextCursor::Document);
                if (changes.contains("text")) cursor.insertText(changes.value("text").toString());
                cursor.select(QTextCursor::Document);
                QJsonObject characterStyle = style;
                characterStyle.remove("align");
                // Changing only the alignment keeps the formatting of each run.
                if (!characterStyle.isEmpty())
                {
                    QTextCharFormat format;
                    format.setFont(after.font);
                    format.setForeground(after.color);
                    cursor.mergeCharFormat(format);
                }
                if (style.contains("align"))
                {
                    QTextBlockFormat format;
                    format.setAlignment(UBAPIValue::alignment(style.value("align").toString()));
                    cursor.mergeBlockFormat(format);
                }
                cursor.endEditBlock();
                textEdited = text->document()->availableUndoSteps() > previousSteps;
            }
            after.apply(item);
            if (scene->isURStackIsEnabled())
                UBApplication::undoStack->push(new UBGraphicsItemEditUndoCommand(item, before, textEdited));
            updated = descriptor(*scene, item, canUnlock());
        }
        if (guard && !isClosed())
            finish(id, QJsonObject{{"object", updated}, {"sequence", static_cast<double>(mSequence)}});
    }, UBAPIProfiles::Board);
}
