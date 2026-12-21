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

#include "api/core/UBAPIObjectObserver.h"
#include "api/core/UBAPIValue.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QHash>
#include <QJsonArray>
#include <QPointer>
#include <QSet>
#include <QSizeF>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "core/UB.h"
#include "domain/UBGraphicsMediaItem.h"
#include "domain/UBGraphicsPolygonItem.h"
#include "domain/UBGraphicsShapeItem.h"
#include "domain/UBGraphicsStroke.h"
#include "domain/UBGraphicsTextItem.h"
#include "domain/UBItem.h"
#include "domain/UBMediaAssetItem.h"

namespace
{
    QJsonObject rectangle(const QRectF& value)
    {
        return {{"x", value.x()}, {"y", value.y()}, {"width", value.width()}, {"height", value.height()}};
    }

    QString objectType(const QGraphicsItem& item)
    {
        switch (item.type())
        {
            case UBGraphicsItemType::PixmapItemType: return "image";
            case UBGraphicsItemType::SvgItemType: return "svg";
            case UBGraphicsItemType::ShapeItemType: return "shape";
            case UBGraphicsItemType::PDFItemType: return "pdf";
            case UBGraphicsItemType::TextItemType: return "text";
            case UBGraphicsItemType::AudioItemType: return "audio";
            case UBGraphicsItemType::VideoItemType: return "video";
            case UBGraphicsItemType::GraphicsWidgetItemType: return "widget";
            case UBGraphicsItemType::groupContainerType: return "group";
            case UBGraphicsItemType::CurtainItemType: return "curtain";
            case UBGraphicsItemType::RulerItemType: return "ruler";
            case UBGraphicsItemType::CompassItemType: return "compass";
            case UBGraphicsItemType::ProtractorItemType: return "protractor";
            case UBGraphicsItemType::TriangleItemType: return "triangle";
            case UBGraphicsItemType::AxesItemType: return "axes";
            case UBGraphicsItemType::cacheItemType: return "mask";
            case UBGraphicsItemType::MagnifierItemType: return "magnifier";
            default: return {};
        }
    }

    bool selected(const QGraphicsItem& item)
    {
        for (auto* current = &item; current; current = current->parentItem())
            if (current->isSelected())
                return true;
        return false;
    }

    bool locked(const QGraphicsItem& item)
    {
        for (auto* current = &item; current; current = current->parentItem())
            if (current->data(UBGraphicsItemData::ItemLocked).toBool())
                return true;
        return false;
    }

    // Native instruments other than the curtain have no item delegate.
    bool removable(const QString& type)
    {
        static const QStringList instruments{"ruler", "compass", "protractor", "triangle", "axes", "mask", "magnifier"};
        return !instruments.contains(type);
    }

    // Keys of a captured descriptor; getCapabilities declares the same lists.
    QStringList readableProperties(const QString& type)
    {
        QStringList properties{"objectId", "type", "role", "bounds", "geometry", "selected", "visible",
                               "hiddenOnDisplay", "opacity", "protection", "zOrder", "parentId", "childIds",
                               "resourceId", "resourceOrigin", "editableProperties", "operations"};
        if (type == "text")
        {
            properties << "text" << "contentWidth" << "style" << "runs";
        }
        else if (type == "shape")
        {
            properties << "shape" << "style";
        }
        else if (type == "stroke")
        {
            properties << "tool" << "style" << "contourRevision";
        }
        else if (type == "audio" || type == "video")
        {
            properties << "media";
        }
        return properties;
    }

    // Changes accepted by updateObject; the properties of a shape depend on its kind.
    QStringList editableProperties(const QString& type, const QString& shape = {})
    {
        const QStringList frame{"geometry.x", "geometry.y", "geometry.width", "geometry.height"};
        if (type == "stroke")
        {
            return frame + QStringList{"style.color"};
        }
        if (type == "shape")
        {
            QStringList coordinates;
            UBGraphicsShapeItem::Kind kind = UBGraphicsShapeItem::Kind::Rectangle;
            if (!shape.isEmpty() && UBGraphicsShapeItem::parseKind(shape, kind))
            {
                if (UBGraphicsShapeItem::isBoxKind(kind))
                {
                    coordinates = frame;
                }
                else if (UBGraphicsShapeItem::isLineKind(kind))
                {
                    coordinates = QStringList{"geometry.x1", "geometry.y1", "geometry.x2", "geometry.y2"};
                }
                else if (UBGraphicsShapeItem::isPointListKind(kind))
                {
                    coordinates = QStringList{"geometry.points"};
                }
                else if (UBGraphicsShapeItem::isCircleKind(kind))
                {
                    coordinates = QStringList{"geometry.cx", "geometry.cy", "geometry.radius"};
                }
                else if (UBGraphicsShapeItem::isArcKind(kind))
                {
                    coordinates = QStringList{"geometry.cx", "geometry.cy", "geometry.radius",
                                              "geometry.startAngle", "geometry.spanAngle"};
                }
                if (UBGraphicsShapeItem::hasFill(kind))
                {
                    coordinates << "style.fill";
                }
            }
            else
            {
                coordinates = frame + QStringList{"style.fill"};
            }
            return coordinates + QStringList{"geometry.sceneTransform", "style.outline", "style.thickness",
                                             "hiddenOnDisplay"};
        }
        QStringList properties = frame + QStringList{"geometry.sceneTransform"};
        if (type == "text")
        {
            properties << "text" << "runs" << "style.fontFamily" << "style.fontSize" << "style.bold" << "style.italic"
                       << "style.underline" << "style.color" << "style.align";
        }
        if (removable(type))
        {
            properties << "hiddenOnDisplay";
        }
        return properties;
    }

    // Commands accepted for an unprotected object: what updateObject can change, restack, lock or set
    // as page background, then group/ungroup, removeObject, which needs the native item delegate, and duplicateObject.
    QStringList operations(const QStringList& editable, bool removable, bool restackable, bool lockable,
                           bool backgroundable, bool groupable, bool ungroupable)
    {
        QStringList result;
        if (editable.contains("geometry.x") || editable.contains("geometry.x1")
            || editable.contains("geometry.cx") || editable.contains("geometry.points"))
        {
            result << "move";
        }
        if (editable.contains("geometry.width") || editable.contains("geometry.x2")
            || editable.contains("geometry.radius") || editable.contains("geometry.points"))
        {
            result << "resize";
        }
        if (editable.contains("geometry.sceneTransform"))
        {
            result << "rotate";
        }
        if (restackable)
        {
            result << "reorder";
        }
        if (lockable)
        {
            result << "lock";
        }
        if (backgroundable)
        {
            result << "background";
        }
        if (groupable)
        {
            result << "group";
        }
        if (ungroupable)
        {
            result << "ungroup";
        }
        if (removable)
        {
            result << "remove";
        }
        result << "duplicate";
        return result;
    }

    // Strokes only accept a frame and a color, and a PDF page always lies in the background layer.
    bool restackable(const QString& type)
    {
        return type != "stroke" && type != "pdf";
    }

    // Locking goes through the native item delegate too; strokes only accept a frame and a color.
    bool lockable(const QString& type)
    {
        return removable(type) && type != "stroke";
    }

    // Only image, SVG and shape items set ItemCanBeSetAsBackground and persist as page backgrounds.
    bool backgroundable(const QString& type)
    {
        return type == "image" || type == "svg" || type == "shape";
    }

    // Any top-level delegate-backed object other than a group or PDF background can join a group.
    bool groupable(const QString& type)
    {
        return removable(type) && type != "group" && type != "pdf";
    }

    bool ungroupable(const QString& type)
    {
        return type == "group";
    }

    bool isBackgroundable(const QGraphicsItem& item)
    {
        return !item.parentItem() && item.data(UBGraphicsItemData::ItemCanBeSetAsBackground).toBool();
    }

    bool isUnbackgroundable(const QGraphicsItem& item, const UBGraphicsScene& scene)
    {
        return scene.isBackgroundObject(&item) && !locked(item)
            && item.data(UBGraphicsItemData::ItemCanBeSetAsBackground).toBool();
    }

    // Native instruments sit on the page without being part of its content.
    QString role(const QString& type, const QGraphicsItem& item, const UBGraphicsScene& scene)
    {
        if (scene.isBackgroundObject(&item))
        {
            return "background";
        }
        static const QStringList tools{"curtain", "ruler", "compass", "protractor", "triangle", "axes", "mask", "magnifier"};
        return tools.contains(type) ? "tool" : "content";
    }

    using StackKey = std::vector<std::pair<qreal, int>>;

    // Painting position of an item, compared level by level from its top-level ancestor down.
    // The own z value ignores the temporary top layer of a selected object.
    StackKey stackKey(const QGraphicsItem& item, const QHash<const QGraphicsItem*, int>& paintIndex)
    {
        StackKey key;
        for (auto* current = &item; current; current = current->parentItem())
        {
            const QVariant ownZ = current->data(UBGraphicsItemData::ItemOwnZValue);
            key.emplace_back(ownZ.isValid() ? ownZ.toReal() : current->zValue(), paintIndex.value(current));
        }
        std::reverse(key.begin(), key.end());
        return key;
    }

    // Objects whose position among the others changed. A rank shifted by an insertion or a removal
    // is not a change: an object stays in place when every longest run of objects kept in their
    // previous order goes through it.
    QSet<QString> restacked(const QStringList& before, const QStringList& after)
    {
        QHash<QString, int> previousRank;
        for (int index = 0; index < before.size(); ++index)
        {
            previousRank.insert(before.at(index), index);
        }
        std::vector<QString> ids;
        std::vector<int> ranks;
        for (const QString& id : after)
        {
            const auto rank = previousRank.constFind(id);
            if (rank != previousRank.cend())
            {
                ids.push_back(id);
                ranks.push_back(*rank);
            }
        }
        if (std::is_sorted(ranks.cbegin(), ranks.cend()))
        {
            return {};
        }
        // Length of the longest increasing run ending at each position (patience sorting).
        const auto runLengths = [](const std::vector<int>& values)
        {
            std::vector<int> tails;
            std::vector<int> lengths;
            for (const int value : values)
            {
                const auto tail = std::lower_bound(tails.begin(), tails.end(), value);
                lengths.push_back(static_cast<int>(tail - tails.begin()) + 1);
                if (tail == tails.end())
                {
                    tails.push_back(value);
                }
                else
                {
                    *tail = value;
                }
            }
            return lengths;
        };
        const std::vector<int> ending = runLengths(ranks);
        std::vector<int> mirrored;
        for (auto rank = ranks.crbegin(); rank != ranks.crend(); ++rank)
        {
            mirrored.push_back(-*rank);
        }
        std::vector<int> starting = runLengths(mirrored);
        std::reverse(starting.begin(), starting.end());
        const int longest = *std::max_element(ending.cbegin(), ending.cend());
        std::vector<int> candidates(longest + 1, 0);
        for (size_t index = 0; index < ranks.size(); ++index)
        {
            if (ending[index] + starting[index] - 1 == longest)
            {
                ++candidates[ending[index]];
            }
        }
        QSet<QString> result;
        for (size_t index = 0; index < ranks.size(); ++index)
        {
            if (ending[index] + starting[index] - 1 != longest || candidates[ending[index]] > 1)
            {
                result.insert(ids[index]);
            }
        }
        return result;
    }

    // Sibling lists, bottom to top, keyed by parent identity (empty for top-level objects).
    QHash<QString, QStringList> siblings(const QMap<QString, QJsonObject>& objects, const QStringList& order)
    {
        QHash<QString, QStringList> result;
        for (const QString& id : order)
        {
            result[objects.value(id).value("parentId").toString()].append(id);
        }
        return result;
    }

    QJsonObject describe(const QGraphicsItem& item, const QUuid& id, const QString& type,
                         const UBGraphicsScene& scene)
    {
        return {{"objectId", id.toString(QUuid::WithoutBraces)}, {"type", type}, {"role", role(type, item, scene)},
                {"bounds", rectangle(item.sceneBoundingRect())}, {"selected", selected(item)},
                {"visible", item.isVisible()},
                {"hiddenOnDisplay", item.data(UBGraphicsItemData::ItemLayerType).toInt() == UBItemLayerType::Control},
                {"opacity", item.effectiveOpacity()},
                {"protection", QJsonObject{{"locked", locked(item)}, {"background", scene.isBackgroundObject(&item)}}},
                {"resourceId", QJsonValue::Null}, {"resourceOrigin", QJsonValue::Null},
                {"editableProperties", QJsonArray{}}};
    }

    QJsonArray selectedIds(const QMap<QString, QJsonObject>& objects)
    {
        QJsonArray result;
        for (auto it = objects.cbegin(); it != objects.cend(); ++it)
            if (it.value().value("selected").toBool())
                result.append(it.key());
        return result;
    }

    // Descriptor keys whose value differs. Selection, stacking and playback are reported separately.
    QStringList changedProperties(const QJsonObject& before, const QJsonObject& after)
    {
        QStringList keys = before.keys() + after.keys();
        keys.removeDuplicates();
        keys.sort();
        QStringList result;
        for (const QString& key : std::as_const(keys))
        {
            if (key != "selected" && key != "zOrder" && key != "media" && before.value(key) != after.value(key))
            {
                result.append(key);
            }
        }
        return result;
    }

    // Size of an object's frame once placed in the scene.
    QSizeF placedSize(const QJsonObject& geometry)
    {
        const QJsonArray transform = geometry.value("sceneTransform").toArray();
        if (transform.size() != 9)
        {
            return {geometry.value("width").toDouble(), geometry.value("height").toDouble()};
        }
        const QJsonObject frame = geometry.value("localFrame").toObject();
        return {std::hypot(transform.at(0).toDouble(), transform.at(1).toDouble()) * frame.value("width").toDouble(),
                std::hypot(transform.at(3).toDouble(), transform.at(4).toDouble()) * frame.value("height").toDouble()};
    }

    // Angle between the horizontal axes of two placements; strokes have none.
    double turn(const QJsonObject& from, const QJsonObject& to)
    {
        const QJsonArray a = from.value("sceneTransform").toArray();
        const QJsonArray b = to.value("sceneTransform").toArray();
        if (a.size() != 9 || b.size() != 9)
        {
            return 0;
        }
        const double ax = a.at(0).toDouble();
        const double ay = a.at(1).toDouble();
        const double bx = b.at(0).toDouble();
        const double by = b.at(1).toDouble();
        return std::atan2(ax * by - ay * bx, ax * bx + ay * by);
    }

    // Names a change after the native operation it matches, in the vocabulary of `operations`.
    QString interaction(const QJsonObject& before, const QJsonObject& after, const QStringList& changed)
    {
        static const QStringList placement{"bounds", "contentWidth", "contourRevision", "geometry"};
        constexpr double tolerance = 1e-6;
        if (changed.isEmpty())
        {
            return "reorder";
        }
        for (const QString& property : changed)
        {
            if (!placement.contains(property))
            {
                return "edit";
            }
        }
        const QJsonObject from = before.value("geometry").toObject();
        const QJsonObject to = after.value("geometry").toObject();
        const QSizeF growth = placedSize(to) - placedSize(from);
        const bool sameSize = std::abs(growth.width()) <= tolerance && std::abs(growth.height()) <= tolerance;
        const bool moved = before.value("bounds") != after.value("bounds");
        if (!from.contains("sceneTransform") || !to.contains("sceneTransform"))
        {
            // Strokes only expose scene bounds: a translation is the only change told apart.
            return sameSize && moved ? "move" : "edit";
        }
        if (std::abs(turn(from, to)) > tolerance)
        {
            return "rotate";
        }
        if (!sameSize)
        {
            return "resize";
        }
        return moved ? "move" : "edit";
    }
}

UBAPIObjectObserver::UBAPIObjectObserver(const std::shared_ptr<UBGraphicsScene>& scene, bool canUnlock, QObject* parent)
    : QObject(parent)
    , mScene(scene)
    , mCanUnlock(canUnlock)
    , mSnapshot(capture(*scene, canUnlock))
{
    connect(scene.get(), &UBGraphicsScene::contentCommitted, this, &UBAPIObjectObserver::refresh);
    connect(scene.get(), &UBGraphicsScene::contentManipulated, this, [this]
    {
        if (mStartQueued || !mStarted.isEmpty())
        {
            return;
        }
        // Queued so that every item moved by the same input event is compared at once.
        mStartQueued = true;
        QMetaObject::invokeMethod(this, &UBAPIObjectObserver::reportStart, Qt::QueuedConnection);
    });
}

QJsonArray UBAPIObjectObserver::selection() const
{
    return selectedIds(mSnapshot.objects);
}

QStringList UBAPIObjectObserver::objectTypes()
{
    return {"image", "svg", "shape", "pdf", "text", "audio", "video", "widget", "group", "stroke",
            "curtain", "ruler", "compass", "protractor", "triangle", "axes", "mask", "magnifier"};
}

bool UBAPIObjectObserver::isRestackable(const QGraphicsItem& item)
{
    // The background layer has a single z value, so its objects cannot be ordered.
    const int layer = item.data(UBGraphicsItemData::itemLayerType).toInt();
    return layer != itemLayerType::NoLayer && layer != itemLayerType::BackgroundItem;
}

bool UBAPIObjectObserver::isUnlockable(const QGraphicsItem& item, const UBGraphicsScene& scene)
{
    if (!item.data(UBGraphicsItemData::ItemLocked).toBool() || scene.isBackgroundObject(&item))
    {
        return false;
    }
    for (auto* ancestor = item.parentItem(); ancestor; ancestor = ancestor->parentItem())
    {
        if (ancestor->data(UBGraphicsItemData::ItemLocked).toBool())
        {
            return false;
        }
    }
    const auto* graphicsItem = dynamic_cast<const UBGraphicsItem*>(&item);
    return graphicsItem && graphicsItem->Delegate();
}

QJsonObject UBAPIObjectObserver::descriptors(bool canUnlock)
{
    QJsonObject result;
    for (const QString& type : objectTypes())
    {
        QStringList accepted = operations(editableProperties(type), removable(type), restackable(type),
                                          lockable(type), backgroundable(type), groupable(type), ungroupable(type));
        if (canUnlock && lockable(type))
        {
            accepted << "unlock";
        }
        QJsonObject descriptor{{"readable", QJsonArray::fromStringList(readableProperties(type))},
                               {"editable", QJsonArray::fromStringList(editableProperties(type))},
                               {"operations", QJsonArray::fromStringList(accepted)}};
        if (type == "shape")
        {
            QStringList editable;
            QJsonObject byShape;
            for (const auto kind : UBGraphicsShapeItem::allKinds())
            {
                const QString shape = UBGraphicsShapeItem::kindName(kind);
                const QStringList properties = editableProperties(type, shape);
                editable += properties;
                byShape.insert(shape, QJsonArray::fromStringList(properties));
            }
            editable.removeDuplicates();
            descriptor.insert("editable", QJsonArray::fromStringList(editable));
            descriptor.insert("editableByShape", byShape);
        }
        result.insert(type, descriptor);
    }
    return result;
}

UBAPIObjectObserver::Snapshot UBAPIObjectObserver::capture(const UBGraphicsScene& scene, bool canUnlock)
{
    Snapshot result;
    struct StrokeParts
    {
        const UBGraphicsStroke* stroke = nullptr;
        QList<const UBGraphicsPolygonItem*> polygons;
    };
    QMap<QString, StrokeParts> strokes;
    const QList<QGraphicsItem*> items = scene.items(Qt::AscendingOrder);
    QHash<const QGraphicsItem*, int> paintIndex;
    for (int index = 0; index < items.size(); ++index)
    {
        paintIndex.insert(items.at(index), index);
    }
    QHash<const QGraphicsItem*, QString> objectIds;
    QHash<QString, const QGraphicsItem*> anchors;
    std::vector<std::pair<StackKey, QString>> stacking;

    for (auto* graphics : items)
    {
        const auto* item = dynamic_cast<const UBItem*>(graphics);
        if (!item)
            continue;
        if (const auto* polygon = dynamic_cast<const UBGraphicsPolygonItem*>(graphics))
        {
            const auto* stroke = polygon->stroke();
            if (!stroke)
                continue;
            const QString id = stroke->uuid().toString(QUuid::WithoutBraces);
            auto& parts = strokes[id];
            if (stroke->uuid().isNull() || (parts.stroke && parts.stroke != stroke))
                return {{}, "The scene contains ambiguous logical stroke identities."};
            parts.stroke = stroke;
            parts.polygons.append(polygon);
            continue;
        }
        const QString type = objectType(*graphics);
        if (type.isEmpty())
            continue;
        const QString id = item->uuid().toString(QUuid::WithoutBraces);
        if (item->uuid().isNull() || result.objects.contains(id))
            return {{}, "The scene contains ambiguous object identities."};

        QJsonObject object = describe(*graphics, item->uuid(), type, scene);
        const QTransform transform = graphics->sceneTransform();
        object.insert("geometry", QJsonObject{{"localFrame", rectangle(graphics->boundingRect())},
            {"sceneTransform", QJsonArray{transform.m11(), transform.m12(), transform.m13(),
                                         transform.m21(), transform.m22(), transform.m23(),
                                         transform.m31(), transform.m32(), transform.m33()}}});
        if (type != "shape")
        {
            auto geometry = object.value("geometry").toObject();
            geometry.insert("x", transform.dx());
            geometry.insert("y", transform.dy());
            geometry.insert("width", graphics->boundingRect().width() * (type == "text" ? 1 : std::hypot(transform.m11(), transform.m12())));
            geometry.insert("height", graphics->boundingRect().height() * (type == "text" ? 1 : std::hypot(transform.m21(), transform.m22())));
            object.insert("geometry", geometry);
        }
        if (const auto* asset = dynamic_cast<const UBMediaAssetItem*>(graphics))
            if (!asset->mediaAssetUuid().isNull())
                object.insert("resourceId", asset->mediaAssetUuid().toString(QUuid::WithoutBraces));
        if (!item->sourceUrl().isEmpty()) object.insert("resourceOrigin", item->sourceUrl().toString());
        if (!item->sourceResourceId().isEmpty()) object.insert("resourceId", item->sourceResourceId());
        QStringList editable = editableProperties(type);
        if (const auto* shape = dynamic_cast<const UBGraphicsShapeItem*>(graphics))
        {
            const auto& definition = shape->definition();
            QJsonObject geometry = object.value("geometry").toObject();
            QJsonObject coordinates;
            if (UBGraphicsShapeItem::isBoxKind(definition.kind))
            {
                coordinates = rectangle(QRectF(definition.first, definition.second));
            }
            else if (UBGraphicsShapeItem::isLineKind(definition.kind))
            {
                coordinates = QJsonObject{{"x1", definition.first.x()}, {"y1", definition.first.y()},
                                          {"x2", definition.second.x()}, {"y2", definition.second.y()}};
            }
            else if (UBGraphicsShapeItem::isPointListKind(definition.kind))
            {
                QJsonArray pts;
                for (const QPointF& pt : definition.points)
                {
                    pts.append(QJsonObject{{"x", pt.x()}, {"y", pt.y()}});
                }
                coordinates = QJsonObject{{"points", pts}};
            }
            else if (UBGraphicsShapeItem::isCircleKind(definition.kind))
            {
                coordinates = QJsonObject{{"cx", definition.center.x()}, {"cy", definition.center.y()},
                                          {"radius", definition.radius}};
            }
            else if (UBGraphicsShapeItem::isArcKind(definition.kind))
            {
                coordinates = QJsonObject{{"cx", definition.center.x()}, {"cy", definition.center.y()},
                                          {"radius", definition.radius},
                                          {"startAngle", definition.startAngle},
                                          {"spanAngle", definition.spanAngle}};
            }
            for (auto it = coordinates.begin(); it != coordinates.end(); ++it)
                geometry.insert(it.key(), it.value());
            geometry.insert("coordinateSpace", "local");
            object.insert("geometry", geometry);
            object.insert("shape", UBGraphicsShapeItem::kindName(definition.kind));
            QJsonObject style{{"outline", UBAPIValue::color(definition.outline)}, {"thickness", definition.thickness}};
            if (UBGraphicsShapeItem::hasFill(definition.kind))
                style.insert("fill", UBAPIValue::color(definition.fill));
            object.insert("style", style);
            editable = editableProperties(type, UBGraphicsShapeItem::kindName(definition.kind));
        }
        if (const auto* text = dynamic_cast<const UBGraphicsTextItem*>(graphics))
        {
            const auto runStyle = [text](const QTextCharFormat& format) -> QJsonObject
            {
                const QFont resolved = format.font().resolve(text->font());
                const qreal points = resolved.pointSizeF() > 0 ? resolved.pointSizeF()
                                     : resolved.pixelSize() / text->pixelsPerPoint();
                const QColor foreground = format.foreground().style() == Qt::NoBrush
                    ? text->defaultTextColor() : format.foreground().color();
                return {{"fontFamily", resolved.family()}, {"fontSize", points},
                        {"bold", resolved.bold()}, {"italic", resolved.italic()},
                        {"underline", resolved.underline()},
                        {"color", UBAPIValue::color(foreground)}};
            };
            QJsonArray runs;
            auto appendRun = [&runs](const QString& piece, const QJsonObject& style)
            {
                if (piece.isEmpty())
                {
                    return;
                }
                if (!runs.isEmpty())
                {
                    QJsonObject previous = runs.last().toObject();
                    if (previous.value("style").toObject() == style)
                    {
                        previous.insert("text", previous.value("text").toString() + piece);
                        runs.replace(runs.size() - 1, previous);
                        return;
                    }
                }
                runs.append(QJsonObject{{"text", piece}, {"style", style}});
            };
            const QString plain = text->toPlainText();
            if (!plain.isEmpty())
            {
                bool firstBlock = true;
                for (QTextBlock block = text->document()->begin(); block.isValid(); block = block.next())
                {
                    if (!firstBlock)
                    {
                        const QJsonObject newlineStyle = runs.isEmpty()
                            ? runStyle(block.charFormat())
                            : runs.last().toObject().value("style").toObject();
                        appendRun(QStringLiteral("\n"), newlineStyle);
                    }
                    firstBlock = false;
                    for (QTextBlock::iterator it = block.begin(); !it.atEnd(); ++it)
                    {
                        const QTextFragment fragment = it.fragment();
                        if (!fragment.isValid())
                        {
                            continue;
                        }
                        QString piece = fragment.text();
                        piece.replace(QChar::LineSeparator, QLatin1Char('\n'));
                        appendRun(piece, runStyle(fragment.charFormat()));
                    }
                }
            }
            QJsonObject firstStyle;
            if (!runs.isEmpty())
            {
                firstStyle = runs.first().toObject().value("style").toObject();
            }
            else
            {
                const QFont font = text->font();
                const qreal points = font.pointSizeF() > 0 ? font.pointSizeF()
                                     : font.pixelSize() / text->pixelsPerPoint();
                firstStyle = {{"fontFamily", font.family()}, {"fontSize", points},
                              {"bold", font.bold()}, {"italic", font.italic()},
                              {"underline", font.underline()},
                              {"color", UBAPIValue::color(text->defaultTextColor())}};
            }
            firstStyle.insert("align", UBAPIValue::alignment(text->document()->firstBlock().blockFormat().alignment()));
            object.insert("text", plain);
            // Width really taken by the lines (frame margins included), so
            // that a caller can lay texts out next to each other.
            object.insert("contentWidth", text->document()->idealWidth());
            object.insert("style", firstStyle);
            object.insert("runs", runs);
        }
        if (const auto* media = dynamic_cast<const UBGraphicsMediaItem*>(graphics))
            object.insert("media", QJsonObject{{"state", media->isPlaying() ? "playing" : media->isPaused() ? "paused" : "stopped"},
                {"position", static_cast<double>(media->mediaPosition())},
                {"duration", static_cast<double>(media->mediaDuration())},
                {"muted", media->isMuted()}});
        // Same rule as the edit commands: a locked parent or child, or the page background, blocks every change.
        const bool isProtected = UBGraphicsItem::isProtected(graphics);
        const bool hasDelegate = UBGraphicsItem::Delegate(graphics) != nullptr;
        object.insert("editableProperties", isProtected ? QJsonArray{} : QJsonArray::fromStringList(editable));
        QStringList accepted;
        if (!isProtected)
        {
            const bool canGroup = hasDelegate && !graphics->parentItem() && groupable(type);
            const bool canUngroup = hasDelegate && ungroupable(type);
            accepted = operations(editable, hasDelegate, isRestackable(*graphics), hasDelegate,
                                  isBackgroundable(*graphics), canGroup, canUngroup);
        }
        else
        {
            if (canUnlock && isUnlockable(*graphics, scene))
            {
                // A locked object only accepts to be unlocked, by the hosts allowed to do so.
                accepted << "unlock";
            }
            if (isUnbackgroundable(*graphics, scene))
            {
                accepted << "background";
            }
        }
        object.insert("operations", QJsonArray::fromStringList(accepted));
        result.objects.insert(id, object);
        objectIds.insert(graphics, id);
        anchors.insert(id, graphics);
        stacking.emplace_back(stackKey(*graphics, paintIndex), id);
    }

    for (auto it = strokes.begin(); it != strokes.end(); ++it)
    {
        if (result.objects.contains(it.key()))
            return {{}, "A stroke and an object share the same identity."};
        auto& parts = it.value();
        // Stable fragment ordering avoids spurious changes caused by Qt's stacking traversal.
        std::sort(parts.polygons.begin(), parts.polygons.end(), [](const auto* left, const auto* right)
        {
            return left->uuid().toString() < right->uuid().toString();
        });
        const auto* first = parts.polygons.first();
        QJsonObject object = describe(*first, parts.stroke->uuid(), "stroke", scene);
        QRectF bounds;
        bool isSelected = false;
        QByteArray contours;
        QDataStream stream(&contours, QIODevice::WriteOnly);
        stream.setVersion(QDataStream::Qt_5_12);
        StackKey lowest;
        for (const auto* polygon : parts.polygons)
        {
            bounds = bounds.united(polygon->sceneBoundingRect());
            isSelected = isSelected || selected(*polygon);
            stream << polygon->mapToScene(polygon->polygon());
            const StackKey key = stackKey(*polygon, paintIndex);
            if (lowest.empty() || key < lowest)
            {
                lowest = key;
            }
        }
        object.insert("bounds", rectangle(bounds));
        object.insert("selected", isSelected);
        auto geometry = rectangle(bounds);
        geometry.insert("coordinateSpace", "scene");
        geometry.insert("extent", rectangle(bounds));
        object.insert("geometry", geometry);
        const bool isProtected = std::any_of(parts.polygons.cbegin(), parts.polygons.cend(), [](const auto* polygon)
        {
            return UBGraphicsItem::isProtected(polygon);
        });
        const QStringList editable = editableProperties("stroke");
        QSet<const UBGraphicsStrokesGroup*> groups;
        for (const auto* polygon : parts.polygons)
        {
            groups.insert(polygon->strokesGroup());
        }
        const UBGraphicsStrokesGroup* singleGroup = groups.size() == 1 ? *groups.cbegin() : nullptr;
        const bool canGroup = singleGroup && !singleGroup->parentItem() && singleGroup->Delegate() != nullptr;
        object.insert("editableProperties", isProtected ? QJsonArray{} : QJsonArray::fromStringList(editable));
        object.insert("operations", isProtected ? QJsonArray{}
                                                : QJsonArray::fromStringList(operations(editable, true, false, false,
                                                                                        false, canGroup, false)));
        object.insert("contourRevision", QString::fromLatin1(QCryptographicHash::hash(contours, QCryptographicHash::Sha256).toHex()));
        object.insert("tool", parts.stroke->drawingTool().isEmpty()
                      ? QJsonValue(QJsonValue::Null) : QJsonValue(parts.stroke->drawingTool()));
        object.insert("style", QJsonObject{{"color", UBAPIValue::color(first->color())},
            {"width", parts.stroke->nominalWidth() > 0 ? QJsonValue(parts.stroke->nominalWidth()) : QJsonValue(QJsonValue::Null)}});
        result.objects.insert(it.key(), object);
        anchors.insert(it.key(), first);
        stacking.emplace_back(lowest, it.key());
    }

    std::sort(stacking.begin(), stacking.end());
    QHash<QString, QJsonArray> children;
    for (const auto& entry : stacking)
    {
        const QString& id = entry.second;
        QJsonValue parentId = QJsonValue::Null;
        // Native containers that are not API objects, such as stroke groups, are skipped.
        for (auto* ancestor = anchors.value(id)->parentItem(); ancestor; ancestor = ancestor->parentItem())
        {
            const auto parent = objectIds.constFind(ancestor);
            if (parent != objectIds.cend())
            {
                parentId = *parent;
                children[*parent].append(id);
                break;
            }
        }
        QJsonObject& object = result.objects[id];
        object.insert("parentId", parentId);
        object.insert("zOrder", static_cast<int>(result.order.size()));
        result.order.append(id);
    }
    for (auto it = result.objects.begin(); it != result.objects.end(); ++it)
    {
        it.value().insert("childIds", children.value(it.key()));
    }
    return result;
}

void UBAPIObjectObserver::reportStart()
{
    mStartQueued = false;
    const auto scene = mScene.lock();
    if (!scene || !mStarted.isEmpty() || !mSnapshot.error.isEmpty() || !scene->isContentChangeInProgress()
        || scene->contentGesture() != UBGraphicsScene::ContentGesture::Manipulation)
    {
        return;
    }
    const Snapshot current = capture(*scene, mCanUnlock);
    if (!current.error.isEmpty())
    {
        return;
    }
    // The committed snapshot still holds the objects as they were before the manipulation.
    QList<QJsonObject> events;
    for (auto it = mSnapshot.objects.cbegin(); it != mSnapshot.objects.cend(); ++it)
    {
        const auto now = current.objects.constFind(it.key());
        if (now == current.objects.cend())
        {
            continue;
        }
        const QStringList changed = changedProperties(it.value(), *now);
        if (changed.isEmpty())
        {
            continue;
        }
        const QString kind = interaction(it.value(), *now, changed);
        mStarted.insert(it.key(), kind);
        events.append({{"object", it.value()},
                       {"phase", "start"},
                       {"interaction", kind},
                       {"changedProperties", QJsonArray::fromStringList(changed)}});
    }
    const UBNativeChange change = scene->contentChange();
    QPointer<UBAPIObjectObserver> guard(this);
    for (const auto& data : events)
    {
        emit objectEvent("objectChanged", data, change);
        if (!guard)
        {
            return;
        }
    }
}

void UBAPIObjectObserver::refresh(const UBNativeChange& change, UBGraphicsScene::ContentGesture gesture)
{
    const auto scene = mScene.lock();
    if (!scene || scene->isContentChangeInProgress())
        return;
    const auto started = std::exchange(mStarted, {});
    Snapshot next = capture(*scene, mCanUnlock);
    if (!next.error.isEmpty())
    {
        mSnapshot.error = next.error;
        return;
    }
    const auto previous = std::move(mSnapshot.objects);
    const QStringList previousOrder = std::move(mSnapshot.order);
    mSnapshot = std::move(next);

    // Ranks shift whenever an object is added or removed below; only a real restacking among
    // siblings is reported.
    QSet<QString> moved;
    const auto previousSiblings = siblings(previous, previousOrder);
    const auto currentSiblings = siblings(mSnapshot.objects, mSnapshot.order);
    for (auto it = currentSiblings.cbegin(); it != currentSiblings.cend(); ++it)
    {
        moved.unite(restacked(previousSiblings.value(it.key()), it.value()));
    }

    QList<QPair<QString, QJsonObject>> events;
    QJsonArray changedStrokes;
    QJsonArray removedStrokes;
    for (auto it = previous.cbegin(); it != previous.cend(); ++it)
        if (!mSnapshot.objects.contains(it.key()))
        {
            events.append({"objectRemoved", {{"objectId", it.key()}, {"object", it.value()}}});
            if (it.value().value("type") == "stroke")
                removedStrokes.append(it.key());
        }
    for (auto it = mSnapshot.objects.cbegin(); it != mSnapshot.objects.cend(); ++it)
    {
        const auto before = previous.constFind(it.key());
        if (before == previous.cend())
        {
            events.append({"objectCreated", {{"object", it.value()}}});
        }
        else
        {
            const QJsonObject media = it.value().value("media").toObject();
            if (!media.isEmpty() && before->value("media").toObject().value("state") != media.value("state"))
            {
                events.append({"mediaStateChanged",
                               {{"objectId", it.key()}, {"state", media.value("state")}, {"position", media.value("position")}}});
            }
            QStringList changed = changedProperties(*before, it.value());
            const bool restackedObject = moved.contains(it.key());
            // A manipulation reported as started always ends, even when the object came back.
            if (changed.isEmpty() && !restackedObject && !started.contains(it.key()))
            {
                continue;
            }
            const QString kind = started.contains(it.key()) ? started.value(it.key())
                                                            : interaction(*before, it.value(), changed);
            if (restackedObject)
            {
                changed.append("zOrder");
                changed.sort();
            }
            events.append({"objectChanged",
                           {{"object", it.value()},
                            {"phase", "end"},
                            {"interaction", kind},
                            {"changedProperties", QJsonArray::fromStringList(changed)}}});
        }
        if (it.value().value("type") == "stroke")
        {
            changedStrokes.append(it.value());
        }
    }
    const QJsonArray selectedObjects = selection();
    if (selectedObjects != selectedIds(previous))
        events.append({"selectionChanged", {{"objectIds", selectedObjects}}});
    if (gesture == UBGraphicsScene::ContentGesture::Stroke && !changedStrokes.isEmpty())
        events.append({"strokeCommitted", {{"objects", changedStrokes}}});
    if (gesture == UBGraphicsScene::ContentGesture::Erase && (!changedStrokes.isEmpty() || !removedStrokes.isEmpty()))
        events.append({"eraseCommitted", {{"objects", changedStrokes}, {"removedObjectIds", removedStrokes}}});

    QPointer<UBAPIObjectObserver> guard(this);
    for (const auto& event : events)
    {
        emit objectEvent(event.first, event.second, change);
        if (!guard)
            return;
    }
}
