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

#include "UBGraphicsShapeItem.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPainter>
#include <QSaveFile>
#include <QStyleOptionGraphicsItem>
#include <QSvgGenerator>

#include <algorithm>
#include <cmath>
#include <limits>

#include "UBGraphicsScene.h"

namespace
{
    bool finitePoint(const QPointF& point)
    {
        return std::isfinite(point.x()) && std::isfinite(point.y());
    }
}

UBGraphicsShapeItem::UBGraphicsShapeItem(QGraphicsItem* parent)
    : QGraphicsPathItem(parent)
{
    setDelegate(new UBGraphicsItemDelegate(this, nullptr, GF_COMMON | GF_REVOLVABLE | GF_FLIPPABLE_ALL_AXIS));
    setFlags(ItemIsMovable | ItemIsSelectable | ItemSendsGeometryChanges);
    setData(UBGraphicsItemData::ItemLayerType, UBItemLayerType::Object);
    setData(UBGraphicsItemData::itemLayerType, itemLayerType::ObjectItem);
    setData(UBGraphicsItemData::ItemCanBeSetAsBackground, true);
    setDefinition(mDefinition);
}

QString UBGraphicsShapeItem::kindName(Kind kind)
{
    switch (kind)
    {
        case Kind::Rectangle: return "rect";
        case Kind::Ellipse: return "ellipse";
        case Kind::Line: return "line";
        case Kind::Arrow: return "arrow";
    }
    return {};
}

bool UBGraphicsShapeItem::parseKind(const QString& name, Kind& kind)
{
    for (const auto candidate : {Kind::Rectangle, Kind::Ellipse, Kind::Line, Kind::Arrow})
    {
        if (name == kindName(candidate))
        {
            kind = candidate;
            return true;
        }
    }
    return false;
}

bool UBGraphicsShapeItem::isValid(const Definition& definition)
{
    const QPointF extent = definition.second - definition.first;
    if (!finitePoint(definition.first) || !finitePoint(definition.second) || !finitePoint(extent) ||
        !definition.outline.isValid() || !definition.fill.isValid() ||
        !std::isfinite(definition.thickness) || definition.thickness <= 0)
        return false;

    switch (definition.kind)
    {
        case Kind::Rectangle:
        case Kind::Ellipse:
            return extent.x() > 0 && extent.y() > 0;
        case Kind::Line:
        case Kind::Arrow:
            return std::isfinite(std::hypot(extent.x(), extent.y())) && !extent.isNull();
    }
    return false;
}

QPainterPath UBGraphicsShapeItem::makePath(const Definition& definition)
{
    QPainterPath path;
    if (definition.kind == Kind::Rectangle)
        path.addRect(QRectF(definition.first, definition.second));
    else if (definition.kind == Kind::Ellipse)
        path.addEllipse(QRectF(definition.first, definition.second));
    else
    {
        path.moveTo(definition.first);
        path.lineTo(definition.second);
        if (definition.kind == Kind::Arrow)
        {
            const QPointF extent = definition.second - definition.first;
            const qreal length = std::hypot(extent.x(), extent.y());
            const QPointF direction = extent / length;
            const QPointF normal(-direction.y(), direction.x());
            const qreal headLength = std::min(length * 0.4, definition.thickness * 4 + 8);
            const QPointF base = definition.second - direction * headLength;
            path.moveTo(definition.second);
            path.lineTo(base + normal * (headLength / 2));
            path.lineTo(base - normal * (headLength / 2));
            path.closeSubpath();
        }
    }
    return path;
}

QByteArray UBGraphicsShapeItem::makeSvg(const QPainterPath& path, const QRectF& bounds,
                                       const QPen& outline, const QBrush& fill, qreal opacity)
{
    QByteArray data;
    QBuffer buffer(&data);
    if (!buffer.open(QIODevice::WriteOnly))
        return {};
    QSvgGenerator generator;
    generator.setOutputDevice(&buffer);
    const QSize size(static_cast<int>(std::ceil(bounds.width())), static_cast<int>(std::ceil(bounds.height())));
    // Use only the view box: physical SVG sizes depend on the reader's DPI.
    // Integer dimensions also prevent fractional geometry from stretching on reload.
    generator.setViewBox(QRectF(QPointF(), size));
    QPainter painter;
    if (!painter.begin(&generator))
        return {};
    painter.setPen(outline);
    painter.setBrush(fill);
    painter.setOpacity(opacity);
    // Keep large scene coordinates out of the SVG's limited numeric precision.
    painter.drawPath(path.translated(-bounds.topLeft()));
    return painter.end() ? data : QByteArray();
}

bool UBGraphicsShapeItem::setDefinition(const Definition& definition)
{
    if (!isValid(definition))
        return false;

    const QPainterPath nextPath = makePath(definition);
    const QPen nextPen(definition.outline, definition.thickness, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    const QBrush nextBrush = definition.kind == Kind::Line ? QBrush(Qt::NoBrush)
                            : QBrush(definition.kind == Kind::Arrow ? definition.outline : definition.fill);
    QGraphicsPathItem prepared(nextPath);
    prepared.setPen(nextPen);
    const QRectF bounds = prepared.boundingRect();
    if (!finitePoint(bounds.topLeft()) || !finitePoint(bounds.bottomRight()) ||
        bounds.width() <= 0 || bounds.height() <= 0 ||
        bounds.width() > std::numeric_limits<int>::max() || bounds.height() > std::numeric_limits<int>::max())
        return false;

    const QByteArray data = makeSvg(nextPath, bounds, nextPen, nextBrush, opacity());
    if (data.isEmpty())
        return false;

    mDefinition = definition;
    mSvgData = data;
    mAssetUuid = createMediaAssetUuid(data);
    setPen(nextPen);
    setBrush(nextBrush);
    setPath(nextPath);
    if (auto owner = scene())
    {
        owner->setModified(true);
        owner->notifyContentChange();
    }
    return true;
}

QSize UBGraphicsShapeItem::svgSize() const
{
    return QSize(static_cast<int>(std::ceil(boundingRect().width())),
                 static_cast<int>(std::ceil(boundingRect().height())));
}

QList<QString> UBGraphicsShapeItem::mediaAssets() const
{
    return {"images/" + mAssetUuid.toString() + ".svg"};
}

void UBGraphicsShapeItem::setMediaAsset(const QString&, const QString&)
{
    // The fallback asset is derived from the definition, never from a mutable file name.
}

bool UBGraphicsShapeItem::persistAsset(const QString& documentPath) const
{
    const QDir directory(documentPath);
    const QString path = directory.filePath(mediaAssets().first());
    if (mSvgData.isEmpty() || QFileInfo(directory.filePath("images")).isSymLink() || QFileInfo(path).isSymLink())
        return false;
    if (QFile::exists(path))
    {
        QFile existing(path);
        return existing.open(QIODevice::ReadOnly) && existing.readAll() == mSvgData && existing.error() == QFile::NoError;
    }
    if (!directory.mkpath("images"))
        return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(mSvgData) != mSvgData.size())
        return false;
    return file.commit();
}

std::shared_ptr<UBGraphicsScene> UBGraphicsShapeItem::scene()
{
    auto owner = dynamic_cast<UBGraphicsScene*>(QGraphicsItem::scene());
    return owner ? owner->shared_from_this() : nullptr;
}

UBItem* UBGraphicsShapeItem::deepCopy() const
{
    auto copy = new UBGraphicsShapeItem();
    copy->setDefinition(mDefinition);
    copy->setUuid(uuid());
    copyItemParameters(copy);
    return copy;
}

void UBGraphicsShapeItem::copyItemParameters(UBItem* item) const
{
    auto copy = dynamic_cast<UBGraphicsShapeItem*>(item);
    if (!copy)
        return;
    copy->setPos(pos());
    copy->setTransform(transform());
    copy->setTransformOriginPoint(transformOriginPoint());
    copy->setRotation(rotation());
    copy->setScale(scale());
    copy->setFlags(flags());
    copy->setOpacity(opacity());
    copy->setVisible(isVisible());
    copy->setZValue(zValue());
    for (int key : {UBGraphicsItemData::ItemLayerType, UBGraphicsItemData::ItemLocked,
                    UBGraphicsItemData::ItemIsHiddenOnDisplay, UBGraphicsItemData::ItemOwnZValue})
        copy->setData(key, data(key));
}

QVariant UBGraphicsShapeItem::itemChange(GraphicsItemChange change, const QVariant& value)
{
    if (change == ItemOpacityHasChanged)
    {
        mSvgData = makeSvg(path(), boundingRect(), pen(), brush(), opacity());
        mAssetUuid = createMediaAssetUuid(mSvgData);
    }
    return QGraphicsPathItem::itemChange(change, Delegate() ? Delegate()->itemChange(change, value) : value);
}

void UBGraphicsShapeItem::mousePressEvent(QGraphicsSceneMouseEvent* event)
{
    if (!Delegate()->mousePressEvent(event))
        QGraphicsPathItem::mousePressEvent(event);
}

void UBGraphicsShapeItem::mouseMoveEvent(QGraphicsSceneMouseEvent* event)
{
    if (!Delegate()->mouseMoveEvent(event))
        QGraphicsPathItem::mouseMoveEvent(event);
}

void UBGraphicsShapeItem::mouseReleaseEvent(QGraphicsSceneMouseEvent* event)
{
    Delegate()->mouseReleaseEvent(event);
    QGraphicsPathItem::mouseReleaseEvent(event);
}

void UBGraphicsShapeItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget)
{
    QStyleOptionGraphicsItem style(*option);
    style.state &= ~QStyle::State_Selected;
    QGraphicsPathItem::paint(painter, &style, widget);
    Delegate()->postpaint(painter, option, widget);
}
