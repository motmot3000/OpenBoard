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

#pragma once

#include <QGraphicsPathItem>
#include <QList>
#include <QStringList>
#include <QVector>

#include "UBMediaAssetItem.h"

class UBGraphicsShapeItem final : public QGraphicsPathItem, public UBMediaAssetItem, public UBGraphicsItem
{
public:
    enum class Kind { Rectangle, Ellipse, Line, Arrow, Polygon, Triangle, Polyline, Circle, Arc };

    struct Definition
    {
        Kind kind = Kind::Rectangle;
        QPointF first;
        QPointF second = QPointF(100, 100);
        QVector<QPointF> points;
        QPointF center;
        qreal radius = 50;
        qreal startAngle = 0;
        qreal spanAngle = 90;
        QColor outline = Qt::black;
        QColor fill = Qt::transparent;
        qreal thickness = 2;
    };

    explicit UBGraphicsShapeItem(QGraphicsItem* parent = nullptr);
    ~UBGraphicsShapeItem() override = default;

    enum { Type = UBGraphicsItemType::ShapeItemType };
    int type() const override { return Type; }

    const Definition& definition() const { return mDefinition; }
    bool setDefinition(const Definition& definition);
    static bool isValid(const Definition& definition);
    static QList<Kind> allKinds();
    static QStringList allKindNames();
    static bool isBoxKind(Kind kind);
    static bool isLineKind(Kind kind);
    static bool isPointListKind(Kind kind);
    static bool isCircleKind(Kind kind);
    static bool isArcKind(Kind kind);
    static bool hasFill(Kind kind);
    static QString kindName(Kind kind);
    static bool parseKind(const QString& name, Kind& kind);

    QByteArray svgData() const { return mSvgData; }
    QSize svgSize() const;
    bool persistAsset(const QString& documentPath) const;
    QList<QString> mediaAssets() const override;
    void setMediaAsset(const QString& documentPath, const QString& mediaAsset) override;
    std::shared_ptr<UBGraphicsScene> scene() override;
    UBItem* deepCopy() const override;
    void copyItemParameters(UBItem* copy) const override;

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override;
    void mousePressEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseMoveEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseReleaseEvent(QGraphicsSceneMouseEvent* event) override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

private:
    static QPainterPath makePath(const Definition& definition);
    static QByteArray makeSvg(const QPainterPath& path, const QRectF& bounds,
                              const QPen& pen, const QBrush& brush, qreal opacity);

    Definition mDefinition;
    QByteArray mSvgData;
    QUuid mAssetUuid;
};
