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
#include "api/core/UBAPIWorkScope.h"

#include <QJsonArray>
#include <QPointer>
#include <algorithm>

#include "board/UBBoardController.h"
#include "core/UBApplication.h"
#include "document/UBDocument.h"
#include "document/UBDocumentProxy.h"
#include "document/UBDocumentToc.h"
#include "domain/UBGraphicsShapeItem.h"
#include "domain/UBSceneContentChange.h"

namespace
{
    // Applies the optional filters of getObjects; objects touching the area count as inside it.
    bool matchesFilters(const QJsonObject& object, const QJsonObject& parameters)
    {
        if (parameters.contains("types") && !parameters.value("types").toArray().contains(object.value("type")))
        {
            return false;
        }
        if (parameters.value("selectedOnly").toBool() && !object.value("selected").toBool())
        {
            return false;
        }
        if (!parameters.contains("area"))
        {
            return true;
        }
        const QJsonObject area = parameters.value("area").toObject();
        const QJsonObject bounds = object.value("bounds").toObject();
        const qreal x = bounds.value("x").toDouble();
        const qreal y = bounds.value("y").toDouble();
        const qreal left = area.value("x").toDouble();
        const qreal top = area.value("y").toDouble();
        return x <= left + area.value("width").toDouble() && left <= x + bounds.value("width").toDouble()
            && y <= top + area.value("height").toDouble() && top <= y + bounds.value("height").toDouble();
    }
}

std::unique_ptr<QGraphicsItem> UBOpenBoardAPI::buildShapeItem(const QJsonObject& parameters,
                                                              QString& errorCode, QString& errorMessage) const
{
    errorCode.clear();
    errorMessage.clear();
    UBGraphicsShapeItem::Definition definition;
    if (!UBGraphicsShapeItem::parseKind(parameters.value("shape").toString(), definition.kind))
    {
        errorCode = "INVALID_ARGUMENT";
        errorMessage = "Unsupported shape kind.";
        return {};
    }
    const auto geometry = parameters.value("geometry").toObject();
    QStringList keys;
    if (UBGraphicsShapeItem::isBoxKind(definition.kind))
    {
        keys = QStringList{"x", "y", "width", "height"};
    }
    else if (UBGraphicsShapeItem::isLineKind(definition.kind))
    {
        keys = QStringList{"x1", "y1", "x2", "y2"};
    }
    else if (UBGraphicsShapeItem::isPointListKind(definition.kind))
    {
        keys = QStringList{"points"};
    }
    else if (UBGraphicsShapeItem::isCircleKind(definition.kind))
    {
        keys = QStringList{"cx", "cy", "radius"};
    }
    else if (UBGraphicsShapeItem::isArcKind(definition.kind))
    {
        keys = QStringList{"cx", "cy", "radius", "startAngle", "spanAngle"};
    }
    if (geometry.size() != keys.size() || std::any_of(keys.cbegin(), keys.cend(),
                                                      [&geometry](const QString& key) { return !geometry.contains(key); }))
    {
        errorCode = "INVALID_ARGUMENT";
        errorMessage = "The geometry must contain exactly: " + keys.join(", ") + '.';
        return {};
    }
    if (UBGraphicsShapeItem::isBoxKind(definition.kind) || UBGraphicsShapeItem::isLineKind(definition.kind))
    {
        definition.first = QPointF(geometry.value(keys[0]).toDouble(), geometry.value(keys[1]).toDouble());
        definition.second = QPointF(geometry.value(keys[2]).toDouble(), geometry.value(keys[3]).toDouble());
        if (UBGraphicsShapeItem::isBoxKind(definition.kind))
        {
            definition.second += definition.first;
        }
    }
    else if (UBGraphicsShapeItem::isPointListKind(definition.kind))
    {
        const QJsonArray rawPoints = geometry.value("points").toArray();
        definition.points.reserve(rawPoints.size());
        for (const auto& entry : rawPoints)
        {
            const QJsonObject pointObj = entry.toObject();
            definition.points.append(QPointF(pointObj.value("x").toDouble(), pointObj.value("y").toDouble()));
        }
    }
    else if (UBGraphicsShapeItem::isCircleKind(definition.kind) || UBGraphicsShapeItem::isArcKind(definition.kind))
    {
        definition.center = QPointF(geometry.value("cx").toDouble(), geometry.value("cy").toDouble());
        definition.radius = geometry.value("radius").toDouble();
        if (UBGraphicsShapeItem::isArcKind(definition.kind))
        {
            definition.startAngle = geometry.value("startAngle").toDouble();
            definition.spanAngle = geometry.value("spanAngle").toDouble();
        }
    }

    const auto style = parameters.value("style").toObject();
    if (!UBGraphicsShapeItem::hasFill(definition.kind) && style.contains("fill"))
    {
        errorCode = "UNSUPPORTED";
        errorMessage = "This shape kind does not have a fill style.";
        return {};
    }
    for (const QString& key : {QString("outline"), QString("fill")})
    {
        if (!style.contains(key))
        {
            continue;
        }
        const QColor value = UBAPIValue::color(style.value(key));
        if (!value.isValid())
        {
            errorCode = "INVALID_ARGUMENT";
            errorMessage = "Colors must use #RRGGBB with a separate opacity.";
            return {};
        }
        (key == "outline" ? definition.outline : definition.fill) = value;
    }
    definition.thickness = style.value("thickness").toDouble(definition.thickness);
    auto item = std::make_unique<UBGraphicsShapeItem>();
    if (!item->setDefinition(definition))
    {
        errorCode = "INVALID_ARGUMENT";
        errorMessage = "The shape must have valid finite geometry and positive thickness.";
        return {};
    }
    return item;
}

void UBOpenBoardAPI::registerObjectCommands()
{
    const QJsonObject string{{"type", "string"}};
    for (const QString& command : {QString("getObjects"), QString("getObject")})
    {
        QJsonObject properties{{"documentId", string}, {"pageId", string}};
        QStringList required{"documentId", "pageId"};
        const bool single = command == "getObject";
        if (single)
        {
            properties.insert("objectId", string);
            required.append("objectId");
        }
        else
        {
            const QStringList types = UBAPIObjectObserver::objectTypes();
            properties.insert("types", QJsonObject{{"type", "array"}, {"minItems", 1}, {"maxItems", types.size()},
                                                   {"items", UBAPIValue::enumeration(types)}});
            properties.insert("area", UBAPIValue::frameSchema());
            properties.insert("selectedOnly", UBAPIValue::boolean());
        }
        registerCommand(command, objectSchema(properties, required),
                        [this, single](const QString& id, const QJsonObject& parameters)
        {
            const QUuid objectId(parameters.value("objectId").toString());
            if (single && objectId.isNull())
            {
                fail(id, "INVALID_ARGUMENT", "The object identity is invalid.");
                return;
            }
            const QJsonObject area = parameters.value("area").toObject();
            if (parameters.contains("area") && (area.value("width").toDouble() <= 0 || area.value("height").toDouble() <= 0))
            {
                fail(id, "INVALID_ARGUMENT", "The area needs a positive width and height.");
                return;
            }
            const auto scene = requireScene(id, parameters.value("documentId").toString(),
                                           parameters.value("pageId").toString());
            if (!scene)
                return;
            QPointer<UBOpenBoardAPI> guard(this);
            QPointer<UBAPIObjectObserver> observer = observeScene(scene);
            scene->flushContentChanges();
            if (!guard || isClosed())
                return;
            if (!observer)
            {
                fail(id, "CONTEXT_CHANGED", "The scene is no longer available in this work scope.");
                return;
            }
            observer->refresh();
            if (!guard || !observer || isClosed())
                return;
            const auto snapshot = observer->snapshot();
            if (!snapshot.error.isEmpty())
            {
                fail(id, "INTERNAL_ERROR", snapshot.error);
                return;
            }
            QJsonObject data{{"sequence", static_cast<double>(mSequence)}};
            if (single)
            {
                const auto found = snapshot.objects.constFind(objectId.toString(QUuid::WithoutBraces));
                if (found == snapshot.objects.cend())
                {
                    fail(id, "NOT_FOUND", "The object does not exist on the requested page.");
                    return;
                }
                data.insert("object", found.value());
            }
            else
            {
                QJsonArray objects;
                for (const QString& objectId : snapshot.order)
                {
                    const QJsonObject object = snapshot.objects.value(objectId);
                    if (matchesFilters(object, parameters))
                    {
                        objects.append(object);
                    }
                }
                data.insert("objects", objects);
            }
            finish(id, data);
        }, UBAPIProfiles::Board);
    }

    registerCommand("addShape", objectSchema({{"documentId", string}, {"pageId", string},
        {"shape", UBAPIValue::shapeKindSchema()},
        {"geometry", UBAPIValue::shapeGeometrySchema()}, {"style", UBAPIValue::shapeStyleSchema()}},
        {"documentId", "pageId", "shape", "geometry"}),
        [this](const QString& id, const QJsonObject& parameters)
    {
        QString errorCode;
        QString errorMessage;
        auto item = buildShapeItem(parameters, errorCode, errorMessage);
        if (!item)
        {
            fail(id, errorCode, errorMessage);
            return;
        }
        const auto scene = requireScene(id, parameters.value("documentId").toString(),
                                        parameters.value("pageId").toString());
        if (!scene)
            return;
        QPointer<UBOpenBoardAPI> guard(this);
        QPointer<UBAPIObjectObserver> observer = observeScene(scene);
        const auto pageIsValid = mScope->pageGuard(scene->document()->uuid(), scene->uuid());
        QJsonObject created;
        {
            UBSceneContentChange change(scene.get(), UBNativeChange::api(id));
            if (!guard || isClosed())
                return;
            // OpenBoard's native undo stack belongs to the active page.
            if (!pageIsValid() || UBApplication::boardController->activeScene() != scene || !observer)
            {
                fail(id, "CONTEXT_CHANGED", "Select the target page before adding a shape.");
                return;
            }
            if (!observer->snapshot().error.isEmpty())
            {
                fail(id, "INTERNAL_ERROR", observer->snapshot().error);
                return;
            }
            const QString objectId = dynamic_cast<UBItem*>(item.get())->uuid().toString(QUuid::WithoutBraces);
            scene->addContentItem(item.release());
            created = UBAPIObjectObserver::capture(*scene, canUnlock()).objects.value(objectId);
        }
        if (guard && !isClosed())
            finish(id, QJsonObject{{"object", created}, {"sequence", static_cast<double>(mSequence)}});
    }, UBAPIProfiles::Board);
    registerObjectEdits();
    registerStrokeCommands();
}

std::shared_ptr<UBGraphicsScene> UBOpenBoardAPI::requireScene(const QString& requestId, const QString& documentId,
                                                            const QString& pageId, bool writable)
{
    const auto document = requireDocument(requestId, documentId);
    if (!document)
        return {};
    const QUuid identity(pageId);
    if (identity.isNull())
    {
        fail(requestId, "INVALID_ARGUMENT", "The page identity is invalid.");
        return {};
    }
    // Checked before loading, so that a page outside the scope is neither loaded nor revealed.
    if (!mScope->containsPage(document->proxy()->uuid(), identity))
    {
        fail(requestId, "NOT_FOUND", "The page is not available in this work scope.");
        return {};
    }
    const int index = document->toc()->findUuid(identity);
    if (index < 0)
    {
        fail(requestId, "NOT_FOUND", "The page does not exist in the requested document.");
        return {};
    }
    const auto valid = mScope->pageGuard(document->proxy()->uuid(), identity);
    QPointer<UBOpenBoardAPI> guard(this);
    const auto scene = document->loadScene(index, false);
    if (!guard || isClosed())
        return {};
    if (!valid() || (scene && scene->uuid() != identity))
    {
        fail(requestId, "CONTEXT_CHANGED", "The target page changed while loading its content.");
        return {};
    }
    if (!scene)
        fail(requestId, "UNAVAILABLE", "The page content could not be loaded.");
    else if (scene->isContentChangeInProgress())
        fail(requestId, "BUSY", "A native content interaction is still in progress.");
    else
    {
        if (writable)
        {
            QPointer<UBAPIObjectObserver> observer = observeScene(scene);
            scene->flushContentChanges();
            if (!guard || isClosed())
                return {};
            if (!valid() || !observer || UBApplication::boardController->activeScene() != scene)
            {
                fail(requestId, "CONTEXT_CHANGED", "Select the target page before editing its content.");
                return {};
            }
            if (!observer->snapshot().error.isEmpty())
            {
                fail(requestId, "INTERNAL_ERROR", observer->snapshot().error);
                return {};
            }
        }
        return scene;
    }
    return {};
}

UBAPIObjectObserver* UBOpenBoardAPI::observeScene(const std::shared_ptr<UBGraphicsScene>& scene)
{
    if (!scene || !scene->document() || !mScope->containsPage(scene->document()->uuid(), scene->uuid()))
        return nullptr;
    if (auto* existing = mObjectObservers.value(scene.get()))
        return existing;
    auto* observer = new UBAPIObjectObserver(scene, canUnlock(), this);
    mObjectObservers.insert(scene.get(), observer);
    connect(scene.get(), &QObject::destroyed, this, [this, key = scene.get(), observer]
    {
        mObjectObservers.remove(key);
        observer->deleteLater();
    });
    connect(observer, &UBAPIObjectObserver::objectEvent, this,
            [this, weakScene = std::weak_ptr<UBGraphicsScene>(scene)](const QString& type, const QJsonObject& data,
                                                                   const UBNativeChange& change)
    {
        const auto target = weakScene.lock();
        if (!target || !target->document())
            return;
        const auto document = mScope->containsPage(target->document()->uuid(), target->uuid())
            ? mScope->document(target->document()->uuid())
            : nullptr;
        if (!document || !document->isPageStructureReady())
            return;
        const int index = document->toc()->findUuid(target->uuid());
        if (index < 0)
            return;
        publish(type, data, change, {{"documentId", document->proxy()->uuid().toString(QUuid::WithoutBraces)},
                                   {"pageId", target->uuid().toString(QUuid::WithoutBraces)}, {"pageIndex", index}});
    });
    return observer;
}
