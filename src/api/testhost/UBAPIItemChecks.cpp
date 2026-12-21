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

#include "api/testhost/UBAPITestHost.h"

#include <QFile>
#include <QPainter>
#include <QRegularExpression>
#include <QStyleOptionGraphicsItem>
#include <QTemporaryDir>
#include <cmath>

#include "adaptors/UBSvgSubsetAdaptor.h"
#include "core/UBApplicationProfile.h"
#include "document/UBDocumentProxy.h"
#include "domain/UBGraphicsGroupContainerItem.h"
#include "domain/UBGraphicsPolygonItem.h"
#include "domain/UBGraphicsScene.h"
#include "domain/UBGraphicsShapeItem.h"
#include "domain/UBGraphicsStroke.h"
#include "domain/UBGraphicsStrokesGroup.h"
#include "domain/UBGraphicsSvgItem.h"
#include "domain/UBGraphicsTextItem.h"

namespace
{
    QSet<QUuid> itemIds(const std::shared_ptr<UBGraphicsScene>& scene)
    {
        QSet<QUuid> result;
        for (auto* graphics : scene->items())
        {
            if (auto* item = dynamic_cast<UBItem*>(graphics))
                result.insert(item->uuid());
        }
        return result;
    }

    QHash<QUuid, UBGraphicsStroke*> strokes(const std::shared_ptr<UBGraphicsScene>& scene)
    {
        QHash<QUuid, UBGraphicsStroke*> result;
        for (auto* graphics : scene->items())
        {
            if (auto* polygon = dynamic_cast<UBGraphicsPolygonItem*>(graphics); polygon && polygon->stroke())
                result.insert(polygon->stroke()->uuid(), polygon->stroke());
        }
        return result;
    }

    bool near(const QRectF& left, const QRectF& right)
    {
        return QLineF(left.topLeft(), right.topLeft()).length() < 0.01 &&
               QLineF(left.bottomRight(), right.bottomRight()).length() < 0.01;
    }

    QSet<QUuid> strokeIds(const std::shared_ptr<UBGraphicsScene>& scene)
    {
        QSet<QUuid> result;
        const auto ids = strokes(scene).keys();
        for (const QUuid& id : ids)
        {
            result.insert(id);
        }
        return result;
    }

    QImage renderItem(QGraphicsItem* item, const QRectF& bounds)
    {
        QImage image(512, 512, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.translate(16, 16);
        painter.scale(2, 2);
        painter.translate(-bounds.x(), -bounds.y());
        painter.setWorldTransform(item->sceneTransform(), true);
        painter.setOpacity(item->effectiveOpacity());
        QStyleOptionGraphicsItem option;
        item->paint(&painter, &option, nullptr);
        return image;
    }

    bool similarRendering(const QImage& expected, const QImage& actual)
    {
        qint64 difference = 0;
        qint64 ink = 0;
        for (int y = 0; y < expected.height(); ++y)
            for (int x = 0; x < expected.width(); ++x)
            {
                const QRgb left = expected.pixel(x, y);
                const QRgb right = actual.pixel(x, y);
                ink += qRed(left) + qGreen(left) + qBlue(left) + qAlpha(left);
                difference += std::abs(qRed(left) - qRed(right)) + std::abs(qGreen(left) - qGreen(right)) +
                              std::abs(qBlue(left) - qBlue(right)) + std::abs(qAlpha(left) - qAlpha(right));
            }
        return ink > 10000 && difference < ink * 0.02;
    }
}

QJsonObject UBAPITestBridge::checkItemIdentity()
{
    const auto failure = [](const QString& message)
    {
        return QJsonObject{{"ok", false}, {"message", message}};
    };
    const auto* profile = UBApplicationProfile::current();
    if (!profile)
        return failure("An isolated profile is required.");
    QTemporaryDir directory(profile->path("temporary/identity-XXXXXX"));
    if (!directory.isValid())
        return failure("Cannot create the identity fixture directory.");
    auto proxy = std::make_shared<UBDocumentProxy>();
    proxy->setPersistencePath(directory.path());
    auto scene = std::make_shared<UBGraphicsScene>(proxy, false);
    auto* text = scene->addText("Persistent identity", QPointF(19, 41));
    auto* group = new UBGraphicsStrokesGroup;
    for (int strokeIndex = 0; strokeIndex < 2; ++strokeIndex)
    {
        auto* stroke = new UBGraphicsStroke(scene);
        stroke->setDrawingAttributes(strokeIndex == 0 ? "pen" : "marker", 6 + strokeIndex);
        for (int segment = 0; segment < 2; ++segment)
        {
            auto* polygon = new UBGraphicsPolygonItem(
                QLineF(segment * 40, strokeIndex * 20, (segment + 1) * 40, strokeIndex * 20),
                6 + strokeIndex);
            polygon->setColor(QColor("#2356A0"));
            polygon->setColorOnLightBackground(QColor("#2356A0"));
            polygon->setColorOnDarkBackground(QColor("#2356A0"));
            polygon->setStroke(stroke);
            polygon->setStrokesGroup(group);
            polygon->setData(UBGraphicsItemData::ItemOwnZValue, segment * 2 + strokeIndex);
            group->addToGroup(polygon);
        }
    }
    group->setPos(60, -20);
    group->setTransform(QTransform().rotate(27).scale(1.2, 0.8));
    scene->addItem(group);
    const auto originalIds = itemIds(scene);
    const auto originalStrokes = strokes(scene);
    const QRectF originalBounds = group->sceneBoundingRect();
    const QTransform originalTransform = group->transform();
    const auto snapshot = scene->sceneDeepCopy();
    auto* snapshotGroup = snapshot->itemForUuid(group->uuid());
    if (snapshot->uuid() != scene->uuid() || itemIds(snapshot) != originalIds ||
        strokeIds(snapshot) != strokeIds(scene) || !snapshotGroup ||
        !near(snapshotGroup->sceneBoundingRect(), originalBounds) || group->transform() != originalTransform)
        return failure("A scene snapshot changed identities or transformed stroke geometry.");

    std::unique_ptr<UBItem> duplicate(UBItem::clone(group, UBItem::ClonePurpose::Duplicate));
    auto* duplicateGroup = dynamic_cast<UBGraphicsStrokesGroup*>(duplicate.get());
    if (!duplicateGroup || originalIds.contains(duplicateGroup->uuid()) ||
        !near(duplicateGroup->sceneBoundingRect(), originalBounds))
        return failure("A duplicate retained the original identity or changed geometry.");
    for (auto* child : duplicateGroup->childItems())
    {
        if (auto* polygon = dynamic_cast<UBGraphicsPolygonItem*>(child))
        {
            if (originalIds.contains(polygon->uuid()) || originalStrokes.contains(polygon->stroke()->uuid()))
                return failure("A duplicate retained a child or logical stroke identity.");
        }
    }

    const QUuid oldId = text->uuid();
    const QUuid newId = QUuid::createUuid();
    text->setUuid(newId);
    if (scene->itemForUuid(oldId) || scene->itemForUuid(newId) != text)
        return failure("Changing an inserted object's identity left a stale index.");
    auto* conflicting = scene->addText("Conflicting identity", QPointF());
    conflicting->setUuid(newId);
    if (scene->itemForUuid(newId))
        return failure("An ambiguous identity resolved to an arbitrary object.");
    scene->removeItem(conflicting);
    scene->deleteItem(conflicting);
    if (scene->itemForUuid(newId) != text)
        return failure("Removing a conflicting object removed the surviving identity.");

    if (!UBSvgSubsetAdaptor::persistScene(proxy, scene, 0))
        return failure("Cannot persist the identity fixture.");
    const QByteArray data = UBSvgSubsetAdaptor::loadSceneAsText(proxy, 0);
    const auto loaded = UBSvgSubsetAdaptor::loadScene(proxy, data);
    if (!loaded || !loaded->itemForUuid(newId) || !loaded->itemForUuid(group->uuid()))
        return failure("Native save/load lost an object or stroke group identity.");
    if (!near(loaded->itemForUuid(group->uuid())->sceneBoundingRect(), originalBounds))
        return failure("Native save/load changed transformed stroke geometry.");
    const auto loadedStrokes = strokes(loaded);
    if (loadedStrokes.size() != originalStrokes.size())
        return failure("Native save/load changed the number of logical strokes.");
    for (auto it = originalStrokes.cbegin(); it != originalStrokes.cend(); ++it)
    {
        const auto* stroke = loadedStrokes.value(it.key());
        if (!stroke || stroke->drawingTool() != it.value()->drawingTool() ||
            stroke->nominalWidth() != it.value()->nominalWidth())
            return failure("Native save/load lost logical stroke identity or drawing attributes.");
    }

    QString legacy = QString::fromUtf8(data);
    legacy.remove(QRegularExpression("\\s+ub:stroke-(uuid|tool|width)=\"[^\"]*\""));
    const auto firstLoad = UBSvgSubsetAdaptor::loadScene(proxy, legacy.toUtf8());
    const auto secondLoad = UBSvgSubsetAdaptor::loadScene(proxy, legacy.toUtf8());
    if (!firstLoad || !secondLoad || strokeIds(firstLoad) != strokeIds(secondLoad))
        return failure("Legacy stroke migration assigned unstable identities.");
    if (firstLoad->isModified())
        return failure("Legacy stroke migration marked an unmodified document as dirty on open.");
    for (auto* stroke : strokes(firstLoad))
    {
        if (!stroke->drawingTool().isEmpty())
            return failure("Legacy stroke migration invented an unrecorded drawing tool.");
    }
    return {{"ok", true}};
}

QJsonObject UBAPITestBridge::checkShapes()
{
    const auto failure = [](const QString& message) { return QJsonObject{{"ok", false}, {"message", message}}; };
    const auto* profile = UBApplicationProfile::current();
    if (!profile)
        return failure("An isolated profile is required.");
    QTemporaryDir directory(profile->path("temporary/shapes-XXXXXX"));
    if (!directory.isValid())
        return failure("Cannot create the shape fixture directory.");
    auto proxy = std::make_shared<UBDocumentProxy>();
    proxy->setPersistencePath(directory.path());
    auto scene = std::make_shared<UBGraphicsScene>(proxy, false);
    auto* group = new UBGraphicsGroupContainerItem;
    scene->addItem(group);
    QList<UBGraphicsShapeItem*> shapes;
    for (const auto kind : UBGraphicsShapeItem::allKinds())
    {
        UBGraphicsShapeItem::Definition definition;
        definition.kind = kind;
        if (UBGraphicsShapeItem::isBoxKind(kind) || UBGraphicsShapeItem::isLineKind(kind))
        {
            definition.first = QPointF(-12.375, 20.125);
            definition.second = QPointF(83.875, kind == UBGraphicsShapeItem::Kind::Line ? 20.125 : 79.625);
            if (kind == UBGraphicsShapeItem::Kind::Ellipse)
            {
                definition.first += QPointF(1234567, 0);
                definition.second += QPointF(1234567, 0);
            }
        }
        else if (kind == UBGraphicsShapeItem::Kind::Polygon)
        {
            definition.points = {QPointF(0, -35.5), QPointF(42.25, -10.125), QPointF(26.5, 38.75),
                                 QPointF(-24.25, 34.5), QPointF(-39.75, -12.25)};
        }
        else if (kind == UBGraphicsShapeItem::Kind::Polyline)
        {
            definition.points = {QPointF(-40.5, 18.25), QPointF(-10.25, -26.5), QPointF(22.75, 24.125),
                                 QPointF(54.5, -14.75)};
        }
        else if (UBGraphicsShapeItem::isCircleKind(kind) || UBGraphicsShapeItem::isArcKind(kind))
        {
            definition.center = QPointF(14.375, -9.625);
            definition.radius = 41.25;
            if (UBGraphicsShapeItem::isArcKind(kind))
            {
                definition.startAngle = 35.5;
                definition.spanAngle = 215.25;
            }
        }
        definition.outline = QColor("#2356A0");
        definition.outline.setAlphaF(0.37193);
        definition.fill = QColor("#F2AA37");
        definition.fill.setAlphaF(0.61427);
        definition.thickness = 3.375;
        auto* item = new UBGraphicsShapeItem;
        if (!item->setDefinition(definition))
        {
            delete item;
            return failure("Valid fractional shape geometry was rejected.");
        }
        scene->addItem(item);
        item->setPos(37.125 + shapes.size() * 140, -15.75);
        item->setTransform(QTransform().rotate(23.125).scale(-1.37, 0.71));
        item->setTransformOriginPoint(3.1, 5.2);
        item->setRotation(17.5);
        item->setScale(0.91);
        item->setOpacity(0.637);
        if (shapes.size() >= 2)
            group->addToGroup(item);
        shapes.append(item);
    }
    group->setTransform(QTransform().rotate(-11.75));
    group->setPos(15.375, 24.125);
    const auto snapshot = scene->sceneDeepCopy();
    if (!UBSvgSubsetAdaptor::persistScene(proxy, scene, 0))
        return failure("Cannot persist the shape fixture.");
    const QByteArray data = UBSvgSubsetAdaptor::loadSceneAsText(proxy, 0);
    const auto loaded = UBSvgSubsetAdaptor::loadScene(proxy, data);
    QString legacy = QString::fromUtf8(data);
    legacy.remove(QRegularExpression("\\s+ub:shape-[a-z0-9-]+=\"[^\"]*\""));
    const auto fallback = UBSvgSubsetAdaptor::loadScene(proxy, legacy.toUtf8());
    QString corrupt = QString::fromUtf8(data);
    corrupt.replace(QRegularExpression("ub:shape-transform=\"[^\"]*\""), "ub:shape-transform=\"matrix(broken)\"");
    const auto invalidMetadata = UBSvgSubsetAdaptor::loadScene(proxy, corrupt.toUtf8());
    if (!snapshot || !loaded || !fallback || !invalidMetadata)
        return failure("Cannot reload the native or fallback shape fixture.");
    for (auto* original : shapes)
    {
        const QString kind = UBGraphicsShapeItem::kindName(original->definition().kind);
        auto* copy = dynamic_cast<UBGraphicsShapeItem*>(snapshot->itemForUuid(original->uuid()));
        auto* restored = dynamic_cast<UBGraphicsShapeItem*>(loaded->itemForUuid(original->uuid()));
        std::unique_ptr<UBItem> duplicate(UBItem::clone(original, UBItem::ClonePurpose::Duplicate));
        auto* cloned = dynamic_cast<UBGraphicsShapeItem*>(duplicate.get());
        if (!copy || !restored || !cloned || cloned->uuid() == original->uuid() ||
            !near(copy->sceneBoundingRect(), original->sceneBoundingRect()) ||
            !near(cloned->boundingRect(), original->boundingRect()) ||
            !near(restored->sceneBoundingRect(), original->sceneBoundingRect()))
            return failure(kind + ": snapshot, duplication or save/load changed identity or geometry.");
        const auto& before = original->definition();
        const auto& after = restored->definition();
        const bool sameGeometry = UBGraphicsShapeItem::isBoxKind(before.kind) || UBGraphicsShapeItem::isLineKind(before.kind)
            ? (before.first == after.first && before.second == after.second)
            : UBGraphicsShapeItem::isPointListKind(before.kind)
                ? (before.points == after.points)
                : UBGraphicsShapeItem::isCircleKind(before.kind)
                    ? (before.center == after.center && before.radius == after.radius)
                    : (before.center == after.center && before.radius == after.radius
                       && before.startAngle == after.startAngle && before.spanAngle == after.spanAngle);
        if (before.kind != after.kind || !sameGeometry ||
            before.thickness != after.thickness || before.outline != after.outline || before.fill != after.fill ||
            original->opacity() != restored->opacity())
            return failure(kind + ": save/load changed the shape definition or opacity.");
        const auto expected = renderItem(original, original->sceneBoundingRect());
        if (!similarRendering(expected, renderItem(restored, original->sceneBoundingRect())))
            return failure(kind + ": native save/load changed rendering.");
        for (const auto& legacyScene : {fallback, invalidMetadata})
        {
            auto* svg = dynamic_cast<UBGraphicsSvgItem*>(legacyScene->itemForUuid(original->uuid()));
            if (!svg || !similarRendering(expected, renderItem(svg, original->sceneBoundingRect())))
                return failure(kind + ": the linked SVG fallback changed placement, geometry or transparency.");
        }
    }
    QFile asset(directory.filePath(shapes.first()->mediaAssets().first()));
    if (!asset.open(QIODevice::WriteOnly | QIODevice::Truncate) || asset.write("damaged") != 7)
        return failure("Cannot prepare an asset write failure.");
    asset.close();
    shapes.first()->setPos(100, 200);
    if (UBSvgSubsetAdaptor::persistScene(proxy, scene, 0) || UBSvgSubsetAdaptor::loadSceneAsText(proxy, 0) != data)
        return failure("An asset write failure overwrote the saved page.");
    return {{"ok", true}};
}
