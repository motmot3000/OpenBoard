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

#include "api/core/UBAPIRequestDispatcher.h"
#include <QColor>
#include <QJsonArray>
#include <QRegularExpression>
#include <QTransform>
#include <cmath>

/**
 * Shared JSON schema fragments and value conversions for the native API.
 *
 * Schemas are plain JSON objects consumed by UBAPIRequestDispatcher::validate.
 * Colors travel as {"rgb": "#RRGGBB", "opacity": 0..1} objects; frames carry
 * scene coordinates.
 */
namespace UBAPIValue
{
    inline QJsonObject number() { return {{"type", "number"}}; }
    constexpr double MaximumCoordinate = 1000000;
    inline QJsonObject coordinate()
    {
        return {{"type", "number"}, {"minimum", -MaximumCoordinate}, {"maximum", MaximumCoordinate}};
    }

    // Check both directions: a nearly singular shear can have two short axes
    // but still expand a single view pixel into an enormous local rectangle.
    inline bool validSceneTransform(const QTransform& transform)
    {
        const auto boundedAxes = [](const QTransform& matrix)
        {
            return std::hypot(matrix.m11(), matrix.m12()) <= 10000
                && std::hypot(matrix.m21(), matrix.m22()) <= 10000;
        };
        if (transform.m13() != 0 || transform.m23() != 0 || transform.m33() != 1
            || !boundedAxes(transform) || std::abs(transform.dx()) > MaximumCoordinate
            || std::abs(transform.dy()) > MaximumCoordinate)
        {
            return false;
        }
        bool invertible = false;
        const auto inverse = transform.inverted(&invertible);
        return invertible && boundedAxes(inverse);
    }
    inline QJsonObject string() { return {{"type", "string"}}; }
    inline QJsonObject boolean() { return {{"type", "boolean"}}; }
    inline QJsonObject stringArray() { return {{"type", "array"}, {"items", string()}}; }
    inline QJsonObject enumeration(const QStringList& values)
    {
        return {{"type", "string"}, {"enum", QJsonArray::fromStringList(values)}};
    }
    inline QJsonObject colorSchema()
    {
        return UBAPIRequestDispatcher::objectSchema({{"rgb", string()},
            {"opacity", QJsonObject{{"type", "number"}, {"minimum", 0}, {"maximum", 1}}}}, {"rgb", "opacity"});
    }
    inline QColor color(const QJsonValue& value)
    {
        static const QRegularExpression pattern("^#[0-9a-fA-F]{6}$");
        if (!UBAPIRequestDispatcher::validate(value, colorSchema()) ||
            !pattern.match(value.toObject().value("rgb").toString()).hasMatch())
            return {};
        QColor result(value.toObject().value("rgb").toString());
        result.setAlphaF(value.toObject().value("opacity").toDouble());
        return result;
    }
    inline QJsonObject color(const QColor& value)
    {
        return {{"rgb", value.name(QColor::HexRgb).toUpper()}, {"opacity", value.alphaF()}};
    }
    inline QJsonObject frameSchema(bool required = true)
    {
        return UBAPIRequestDispatcher::objectSchema({{"x", coordinate()}, {"y", coordinate()},
            {"width", coordinate()}, {"height", coordinate()}},
            required ? QStringList{"x", "y", "width", "height"} : QStringList{});
    }
    inline QJsonObject pointSchema()
    {
        return UBAPIRequestDispatcher::objectSchema({{"x", coordinate()}, {"y", coordinate()}}, {"x", "y"});
    }
    inline QJsonObject shapeKindSchema()
    {
        return enumeration({"rect", "ellipse", "line", "arrow", "polygon", "triangle", "polyline", "circle", "arc"});
    }
    inline QJsonObject shapeGeometrySchema()
    {
        return UBAPIRequestDispatcher::objectSchema({
            {"x", coordinate()}, {"y", coordinate()}, {"width", coordinate()}, {"height", coordinate()},
            {"x1", coordinate()}, {"y1", coordinate()}, {"x2", coordinate()}, {"y2", coordinate()},
            {"points", QJsonObject{{"type", "array"}, {"items", pointSchema()}, {"minItems", 2}, {"maxItems", 1024}}},
            {"cx", coordinate()}, {"cy", coordinate()}, {"radius", coordinate()},
            {"startAngle", coordinate()}, {"spanAngle", coordinate()}
        });
    }
    inline QJsonObject shapeStyleSchema()
    {
        return UBAPIRequestDispatcher::objectSchema({{"outline", colorSchema()}, {"fill", colorSchema()},
                                                     {"thickness", coordinate()}});
    }
    // Upper-left placement with natural dimensions when width and height are both omitted.
    inline QJsonObject naturalFrameSchema()
    {
        return UBAPIRequestDispatcher::objectSchema({{"x", coordinate()}, {"y", coordinate()},
            {"width", coordinate()}, {"height", coordinate()}}, {"x", "y"});
    }
    inline QJsonObject textStyleSchema()
    {
        return UBAPIRequestDispatcher::objectSchema({{"fontFamily", string()}, {"fontSize", number()},
            {"bold", boolean()}, {"italic", boolean()}, {"underline", boolean()}, {"color", colorSchema()},
            {"align", enumeration({"left", "center", "right", "justify"})}});
    }
    inline QJsonObject textRunStyleSchema()
    {
        return UBAPIRequestDispatcher::objectSchema({{"fontFamily", string()}, {"fontSize", number()},
            {"bold", boolean()}, {"italic", boolean()}, {"underline", boolean()}, {"color", colorSchema()}});
    }
    inline QJsonObject textRunSchema()
    {
        return UBAPIRequestDispatcher::objectSchema({{"text", string()}, {"style", textRunStyleSchema()}}, {"text"});
    }
    inline QJsonObject textRunsSchema()
    {
        return {{"type", "array"}, {"items", textRunSchema()}, {"minItems", 1}, {"maxItems", 1024}};
    }
    // Paragraph alignment names; anything else reads as left, like the native text editor.
    inline QString alignment(Qt::Alignment value)
    {
        if (value.testFlag(Qt::AlignHCenter))
        {
            return "center";
        }
        if (value.testFlag(Qt::AlignJustify))
        {
            return "justify";
        }
        return value.testFlag(Qt::AlignRight) ? "right" : "left";
    }
    inline Qt::Alignment alignment(const QString& name)
    {
        if (name == "center")
        {
            return Qt::AlignHCenter;
        }
        if (name == "justify")
        {
            return Qt::AlignJustify;
        }
        return name == "right" ? Qt::AlignRight : Qt::AlignLeft;
    }
}
