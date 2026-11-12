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
#include <QJsonArray>
#include <QPointer>
#include <QTextCharFormat>
#include <QTextCursor>
#include <algorithm>
#include <cmath>
#include <utility>

#include "core/UB.h"
#include "domain/UBGraphicsMediaItem.h"
#include "domain/UBGraphicsPolygonItem.h"
#include "domain/UBGraphicsShapeItem.h"
#include "domain/UBGraphicsStroke.h"
#include "domain/UBGraphicsTextItem.h"
#include "domain/UBMediaAssetItem.h"
// Shapes drawn with the shapes palette, in builds that include it.
#if __has_include("domain/shapes/UBShapeFactory.h")
#define UB_API_DRAWN_SHAPES 1
#include "domain/shapes/UB1HEditableGraphicsCircleItem.h"
#include "domain/shapes/UB1HEditableGraphicsSquareItem.h"
#include "domain/shapes/UB3HEditableGraphicsEllipseItem.h"
#include "domain/shapes/UB3HEditableGraphicsRectItem.h"
#include "domain/shapes/UBEditableGraphicsLineItem.h"
#include "domain/shapes/UBEditableGraphicsPolygonItem.h"
#include "domain/shapes/UBEditableGraphicsRegularShapeItem.h"
#endif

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
#ifdef UB_API_DRAWN_SHAPES
            case UBGraphicsItemType::GraphicsShapeItemType:
            case UBGraphicsItemType::GraphicsPathItemType:
            case UBGraphicsItemType::GraphicsRegularPathItemType: return "drawnShape";
#endif
            default: return {};
        }
    }

#ifdef UB_API_DRAWN_SHAPES
    // Shapes drawn with the shapes palette, as opposed to API shapes.
    QString drawnShapeKind(const QGraphicsItem& item)
    {
        if (dynamic_cast<const UBEditableGraphicsLineItem*>(&item)) return "line";
        if (dynamic_cast<const UBEditableGraphicsRegularShapeItem*>(&item)) return "regularPolygon";
        if (dynamic_cast<const UBEditableGraphicsPolygonItem*>(&item)) return "polygon";
        if (dynamic_cast<const UB1HEditableGraphicsCircleItem*>(&item)) return "circle";
        if (dynamic_cast<const UB1HEditableGraphicsSquareItem*>(&item)) return "square";
        if (dynamic_cast<const UB3HEditableGraphicsEllipseItem*>(&item)) return "ellipse";
        if (dynamic_cast<const UB3HEditableGraphicsRectItem*>(&item)) return "rectangle";
        return "other";
    }
#endif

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

    QJsonObject describe(const QGraphicsItem& item, const QUuid& id, const QString& type,
                         const UBGraphicsScene& scene)
    {
        return {{"objectId", id.toString(QUuid::WithoutBraces)}, {"type", type},
                {"bounds", rectangle(item.sceneBoundingRect())}, {"selected", selected(item)},
                {"visible", item.isVisible()}, {"opacity", item.effectiveOpacity()},
                {"protection", QJsonObject{{"locked", locked(item)}, {"background", scene.isBackgroundObject(&item)}}},
                {"resourceId", QJsonValue::Null}, {"resourceOrigin", QJsonValue::Null},
                {"editableProperties", QJsonArray{}}};
    }

    QJsonArray selection(const QMap<QString, QJsonObject>& objects)
    {
        QJsonArray result;
        for (auto it = objects.cbegin(); it != objects.cend(); ++it)
            if (it.value().value("selected").toBool())
                result.append(it.key());
        return result;
    }
}

UBAPIObjectObserver::UBAPIObjectObserver(const std::shared_ptr<UBGraphicsScene>& scene, QObject* parent)
    : QObject(parent)
    , mScene(scene)
    , mSnapshot(capture(*scene))
{
    connect(scene.get(), &UBGraphicsScene::contentCommitted, this, &UBAPIObjectObserver::refresh);
}

QStringList UBAPIObjectObserver::objectTypes()
{
    QStringList types{"image", "svg", "shape", "pdf", "text", "audio", "video", "widget", "group", "stroke",
                      "curtain", "ruler", "compass", "protractor", "triangle", "axes", "mask", "magnifier"};
#ifdef UB_API_DRAWN_SHAPES
    types.insert(3, "drawnShape");
#endif
    return types;
}

UBAPIObjectObserver::Snapshot UBAPIObjectObserver::capture(const UBGraphicsScene& scene)
{
    Snapshot result;
    struct StrokeParts
    {
        const UBGraphicsStroke* stroke = nullptr;
        QList<const UBGraphicsPolygonItem*> polygons;
    };
    QMap<QString, StrokeParts> strokes;

    for (auto* graphics : scene.items())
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
        QJsonArray editable{"geometry.x", "geometry.y", "geometry.width", "geometry.height", "geometry.sceneTransform"};
        if (type == "text")
            editable = {"geometry.x", "geometry.y", "geometry.width", "geometry.height", "geometry.sceneTransform",
                        "text", "style.fontFamily", "style.fontSize", "style.bold", "style.italic", "style.color"};
        if (const auto* shape = dynamic_cast<const UBGraphicsShapeItem*>(graphics))
        {
            const auto& definition = shape->definition();
            const bool box = definition.kind == UBGraphicsShapeItem::Kind::Rectangle ||
                             definition.kind == UBGraphicsShapeItem::Kind::Ellipse;
            QJsonObject geometry = object.value("geometry").toObject();
            const QJsonObject coordinates = box ? rectangle(QRectF(definition.first, definition.second))
                : QJsonObject{{"x1", definition.first.x()}, {"y1", definition.first.y()},
                              {"x2", definition.second.x()}, {"y2", definition.second.y()}};
            for (auto it = coordinates.begin(); it != coordinates.end(); ++it)
                geometry.insert(it.key(), it.value());
            geometry.insert("coordinateSpace", "local");
            object.insert("geometry", geometry);
            object.insert("shape", UBGraphicsShapeItem::kindName(definition.kind));
            QJsonObject style{{"outline", UBAPIValue::color(definition.outline)}, {"thickness", definition.thickness}};
            if (box)
                style.insert("fill", UBAPIValue::color(definition.fill));
            object.insert("style", style);
            editable = box ? QJsonArray{"geometry.x", "geometry.y", "geometry.width", "geometry.height", "style.fill"}
                           : QJsonArray{"geometry.x1", "geometry.y1", "geometry.x2", "geometry.y2"};
            editable.append("geometry.sceneTransform");
            editable.append("style.outline");
            editable.append("style.thickness");
        }
#ifdef UB_API_DRAWN_SHAPES
        if (type == "drawnShape")
            object.insert("shape", drawnShapeKind(*graphics));
#endif
        if (const auto* text = dynamic_cast<const UBGraphicsTextItem*>(graphics))
        {
            QTextCursor cursor(text->document());
            cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
            const QTextCharFormat format = cursor.charFormat();
            const QFont font = text->toPlainText().isEmpty() ? text->font() : format.font();
            const qreal points = font.pointSizeF() > 0 ? font.pointSizeF()
                                : font.pixelSize() / text->pixelsPerPoint();
            object.insert("text", text->toPlainText());
            // Width really taken by the lines (frame margins included), so
            // that a caller can lay texts out next to each other.
            object.insert("contentWidth", text->document()->idealWidth());
            object.insert("style", QJsonObject{{"fontFamily", font.family()}, {"fontSize", points},
                {"bold", font.bold()}, {"italic", font.italic()},
                {"color", UBAPIValue::color(format.foreground().style() == Qt::NoBrush
                               ? text->defaultTextColor() : format.foreground().color())}});
        }
        if (const auto* media = dynamic_cast<const UBGraphicsMediaItem*>(graphics))
            object.insert("media", QJsonObject{{"state", media->isPlaying() ? "playing" : media->isPaused() ? "paused" : "stopped"},
                {"position", static_cast<double>(media->mediaPosition())},
                {"duration", static_cast<double>(media->mediaDuration())}});
        result.objects.insert(id, object);
        result.objects[id].insert("editableProperties", editable);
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
        for (const auto* polygon : parts.polygons)
        {
            bounds = bounds.united(polygon->sceneBoundingRect());
            isSelected = isSelected || selected(*polygon);
            stream << polygon->mapToScene(polygon->polygon());
        }
        object.insert("bounds", rectangle(bounds));
        object.insert("selected", isSelected);
        auto geometry = rectangle(bounds);
        geometry.insert("coordinateSpace", "scene");
        geometry.insert("extent", rectangle(bounds));
        object.insert("geometry", geometry);
        object.insert("editableProperties", QJsonArray{"geometry.x", "geometry.y", "geometry.width", "geometry.height", "style.color"});
        object.insert("contourRevision", QString::fromLatin1(QCryptographicHash::hash(contours, QCryptographicHash::Sha256).toHex()));
        object.insert("tool", parts.stroke->drawingTool().isEmpty()
                      ? QJsonValue(QJsonValue::Null) : QJsonValue(parts.stroke->drawingTool()));
        object.insert("style", QJsonObject{{"color", UBAPIValue::color(first->color())},
            {"width", parts.stroke->nominalWidth() > 0 ? QJsonValue(parts.stroke->nominalWidth()) : QJsonValue(QJsonValue::Null)}});
        result.objects.insert(it.key(), object);
    }
    return result;
}

void UBAPIObjectObserver::refresh(const UBNativeChange& change, UBGraphicsScene::ContentGesture gesture)
{
    const auto scene = mScene.lock();
    if (!scene || scene->isContentChangeInProgress())
        return;
    Snapshot next = capture(*scene);
    if (!next.error.isEmpty())
    {
        mSnapshot.error = next.error;
        return;
    }
    const auto previous = std::move(mSnapshot.objects);
    mSnapshot = std::move(next);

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
        QJsonObject before = previous.value(it.key());
        QJsonObject after = it.value();
        before.remove("selected");
        after.remove("selected");
        if (!previous.contains(it.key()) || before != after)
        {
            events.append({previous.contains(it.key()) ? "objectChanged" : "objectCreated", {{"object", it.value()}}});
            if (it.value().value("type") == "stroke")
                changedStrokes.append(it.value());
        }
    }
    const QJsonArray selectedObjects = selection(mSnapshot.objects);
    if (selectedObjects != selection(previous))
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
