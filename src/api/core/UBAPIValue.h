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
        return UBAPIRequestDispatcher::objectSchema({{"x", number()}, {"y", number()},
            {"width", number()}, {"height", number()}}, required ? QStringList{"x", "y", "width", "height"} : QStringList{});
    }
    inline QJsonObject pointSchema()
    {
        return UBAPIRequestDispatcher::objectSchema({{"x", number()}, {"y", number()}}, {"x", "y"});
    }
    inline QJsonObject shapeKindSchema()
    {
        return enumeration({"rect", "ellipse", "line", "arrow", "polygon", "triangle", "polyline", "circle", "arc"});
    }
    inline QJsonObject shapeGeometrySchema()
    {
        return UBAPIRequestDispatcher::objectSchema({
            {"x", number()}, {"y", number()}, {"width", number()}, {"height", number()},
            {"x1", number()}, {"y1", number()}, {"x2", number()}, {"y2", number()},
            {"points", QJsonObject{{"type", "array"}, {"items", pointSchema()}, {"minItems", 2}, {"maxItems", 1024}}},
            {"cx", number()}, {"cy", number()}, {"radius", number()},
            {"startAngle", number()}, {"spanAngle", number()}
        });
    }
    inline QJsonObject shapeStyleSchema()
    {
        return UBAPIRequestDispatcher::objectSchema({{"outline", colorSchema()}, {"fill", colorSchema()},
                                                     {"thickness", number()}});
    }
    // Upper-left placement with natural dimensions when width and height are both omitted.
    inline QJsonObject naturalFrameSchema()
    {
        return UBAPIRequestDispatcher::objectSchema({{"x", number()}, {"y", number()},
            {"width", number()}, {"height", number()}}, {"x", "y"});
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
