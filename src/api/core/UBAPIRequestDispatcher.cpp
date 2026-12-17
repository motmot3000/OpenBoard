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

#include "api/core/UBAPIRequestDispatcher.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QThread>
#include <QUuid>

#include <cmath>

UBAPIRequestDispatcher::UBAPIRequestDispatcher(QObject* parent, UBAPIHostProfile profile)
    : QObject(parent)
    , mConnectionId(QUuid::createUuid().toString(QUuid::WithoutBraces))
    , mProfile(profile)
{
    registerCommand("getRequestStatus",
                    objectSchema({{"requestId", QJsonObject{{"type", "string"}}}}, {"requestId"}),
                    [this](const QString& id, const QJsonObject& parameters)
    {
        finish(id, requestStatus(parameters.value("requestId").toString()));
    });
}

QString UBAPIRequestDispatcher::connectionId() const
{
    return mConnectionId;
}

UBAPIHostProfile UBAPIRequestDispatcher::hostProfile() const
{
    return mProfile;
}

QStringList UBAPIRequestDispatcher::commandNames() const
{
    QStringList names;
    for (auto it = mCommands.cbegin(); it != mCommands.cend(); ++it)
    {
        if (it.value().allowedProfiles.testFlag(mProfile))
        {
            names.append(it.key());
        }
    }
    names.sort();
    return names;
}

QJsonObject UBAPIRequestDispatcher::commandSchemas() const
{
    QJsonObject schemas;
    for (auto it = mCommands.cbegin(); it != mCommands.cend(); ++it)
    {
        if (it.value().allowedProfiles.testFlag(mProfile))
        {
            schemas.insert(it.key(), it.value().schema);
        }
    }
    return schemas;
}

bool UBAPIRequestDispatcher::isClosed() const
{
    return mClosed;
}

bool UBAPIRequestDispatcher::registerCommand(const QString& name, const QJsonObject& schema, Handler handler,
                                             UBAPIHostProfiles allowedProfiles, int maxParametersBytes)
{
    if (mStarted || mClosed || name.isEmpty() || name.size() > MaximumCommandNameLength
        || mCommands.contains(name) || !handler || maxParametersBytes <= 0)
    {
        return false;
    }
    mCommands.insert(name, {schema, std::move(handler), allowedProfiles, maxParametersBytes});
    return true;
}

QJsonObject UBAPIRequestDispatcher::objectSchema(const QJsonObject& properties, const QStringList& required)
{
    return {{"type", "object"}, {"properties", properties},
            {"required", QJsonArray::fromStringList(required)}, {"additionalProperties", false}};
}

bool UBAPIRequestDispatcher::validate(const QJsonValue& value, const QJsonObject& schema, int depth)
{
    if (depth > MaximumSchemaDepth)
        return false;

    if (value.isNull())
        return schema.value("nullable").toBool(false);

    const QString type = schema.value("type").toString();
    if (type == "object")
    {
        if (!value.isObject())
            return false;
        const QJsonObject object = value.toObject();
        const QJsonObject properties = schema.value("properties").toObject();
        for (const auto& required : schema.value("required").toArray())
        {
            if (!object.contains(required.toString()))
                return false;
        }
        for (auto it = object.constBegin(); it != object.constEnd(); ++it)
        {
            if (!properties.contains(it.key()))
            {
                if (schema.value("additionalProperties").toBool(false))
                    continue; // The action/type-specific schema validates these before use.
                return false;
            }
            if (!validate(it.value(), properties.value(it.key()).toObject(), depth + 1))
                return false;
        }
    }
    else if (type == "array")
    {
        if (!value.isArray())
            return false;
        if ((schema.contains("minItems") && value.toArray().size() < schema.value("minItems").toInt()) ||
            (schema.contains("maxItems") && value.toArray().size() > schema.value("maxItems").toInt()))
            return false;
        for (const auto& item : value.toArray())
        {
            if (!validate(item, schema.value("items").toObject(), depth + 1))
                return false;
        }
    }
    else if (type == "string")
    {
        if (!value.isString())
            return false;
    }
    else if (type == "boolean")
    {
        if (!value.isBool())
            return false;
    }
    else if (type == "number" || type == "integer")
    {
        if (!value.isDouble() || !std::isfinite(value.toDouble()))
            return false;
        const double number = value.toDouble();
        if ((type == "integer" && std::floor(number) != number)
            || (schema.contains("minimum") && number < schema.value("minimum").toDouble())
            || (schema.contains("maximum") && number > schema.value("maximum").toDouble()))
            return false;
    }
    else
    {
        return false;
    }

    return !schema.contains("enum") || schema.value("enum").toArray().contains(value);
}

void UBAPIRequestDispatcher::execute(const QString& requestId, const QString& command, const QVariant& parameters)
{
    Q_ASSERT(QThread::currentThread() == thread());
    mStarted = true;

    if (mClosed)
    {
        emit requestFinished(requestId, errorResult(requestId, "CONTEXT_CHANGED", "The API context is closed."));
        return;
    }

    // A duplicate delivery must neither repeat a mutation nor finish a pending request early.
    const auto existing = mRequests.constFind(requestId);
    if (existing != mRequests.cend())
    {
        if (!existing.value().isEmpty())
        {
            const QJsonObject cached = existing.value();
            emit requestFinished(requestId, cached);
        }
        return;
    }

    const QString prefix = mConnectionId + ':';
    const QString serial = requestId.mid(prefix.size());
    bool validNumber = false;
    const quint64 number = serial.toULongLong(&validNumber);
    if (!requestId.startsWith(prefix) || !validNumber || serial != QString::number(number)
        || number <= mLastRequestNumber || number > MaximumRequestNumber)
    {
        emit requestFinished(requestId, errorResult(requestId, "INVALID_ARGUMENT", "Invalid or expired request identifier."));
        return;
    }
    mLastRequestNumber = number;
    mRequests.insert(requestId, {});
    ++mPendingRequests;

    if (mPendingRequests > MaximumPendingRequests)
    {
        fail(requestId, "BUSY", "Too many pending requests.");
        return;
    }

    if (command.isEmpty() || command.size() > MaximumCommandNameLength)
    {
        fail(requestId, "INVALID_ARGUMENT", "Command name is empty or exceeds the maximum length.");
        return;
    }

    const auto it = mCommands.constFind(command);
    if (it == mCommands.cend())
    {
        fail(requestId, "UNSUPPORTED", "Unknown API command.", {{"command", command}});
        return;
    }
    if (!it.value().allowedProfiles.testFlag(mProfile))
    {
        fail(requestId, "PERMISSION_DENIED", "This host profile is not allowed to call that command.",
             {{"command", command}, {"hostProfile", UBAPIProfiles::name(mProfile)}});
        return;
    }

    const QJsonValue value = QJsonValue::fromVariant(parameters);
    if (!value.isObject() || QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact).size() > it.value().maxParametersBytes
        || !validate(value, it.value().schema))
    {
        fail(requestId, "INVALID_ARGUMENT", "Parameters do not match the command schema.", {{"command", command}});
        return;
    }

    // Copy the callback before invoking it; completion signals can re-enter the dispatcher.
    const Handler handler = it.value().handler;
    handler(requestId, value.toObject());
}

QJsonObject UBAPIRequestDispatcher::errorResult(const QString& requestId, const QString& code,
                                               const QString& message, const QJsonObject& details)
{
    QJsonObject error{{"code", code}, {"message", message}};
    if (!details.isEmpty())
        error.insert("details", details);
    return {{"ok", false}, {"requestId", requestId}, {"error", error}};
}

bool UBAPIRequestDispatcher::finish(const QString& requestId, const QJsonValue& data)
{
    return complete(requestId, {{"ok", true}, {"requestId", requestId}, {"data", data}});
}

bool UBAPIRequestDispatcher::fail(const QString& requestId, const QString& code, const QString& message,
                                 const QJsonObject& details)
{
    return complete(requestId, errorResult(requestId, code, message, details));
}

bool UBAPIRequestDispatcher::complete(const QString& requestId, const QJsonObject& result)
{
    Q_ASSERT(QThread::currentThread() == thread());
    const auto it = mRequests.find(requestId);
    if (it == mRequests.end() || !it.value().isEmpty())
        return false;
    it.value() = result;
    --mPendingRequests;
    mFinishedRequests.enqueue(requestId);
    while (mFinishedRequests.size() > RetainedResults)
        mRequests.remove(mFinishedRequests.dequeue());
    emit requestFinished(requestId, result);
    return true;
}

QJsonObject UBAPIRequestDispatcher::requestStatus(const QString& requestId) const
{
    const auto it = mRequests.constFind(requestId);
    if (it == mRequests.cend())
        return {{"status", "unknown"}};
    if (it.value().isEmpty())
        return {{"status", "pending"}};
    return {{"status", "finished"}, {"result", it.value()}};
}

void UBAPIRequestDispatcher::close()
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (mClosed)
        return;
    mClosed = true;
    const QPointer<UBAPIRequestDispatcher> guard(this);
    const QStringList ids = mRequests.keys();
    for (const QString& id : ids)
    {
        fail(id, "CANCELLED", "The API context was closed.");
        if (!guard)
            return;
    }
    emit closed();
}
