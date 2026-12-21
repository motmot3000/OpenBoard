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

#include "api/core/UBAPIHostProfile.h"

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QQueue>
#include <QVariant>

#include <functional>

/**
 * One dispatcher belongs to one trusted page incarnation, on the GUI thread.
 *
 * Request identifiers are "<connectionId>:<serial>" with strictly increasing
 * serials. A duplicate delivery is answered from the retained results instead of
 * repeating a mutation, and requests still pending at close() are cancelled.
 */
class UBAPIRequestDispatcher : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString connectionId READ connectionId CONSTANT)
    Q_PROPERTY(QStringList commandNames READ commandNames CONSTANT)

public:
    using Handler = std::function<void(const QString&, const QJsonObject&)>;

    explicit UBAPIRequestDispatcher(QObject* parent = nullptr,
                                    UBAPIHostProfile profile = UBAPIHostProfile::Tutorial);

    QString connectionId() const;
    UBAPIHostProfile hostProfile() const;
    QStringList commandNames() const;
    QJsonObject commandSchemas() const;
    bool isClosed() const;

    // Registration is complete before the object is published through QWebChannel.
    bool registerCommand(const QString& name, const QJsonObject& schema, Handler handler,
                         UBAPIHostProfiles allowedProfiles = UBAPIProfiles::All,
                         int maxParametersBytes = MaximumParametersBytes);
    bool finish(const QString& requestId, const QJsonValue& data);
    bool fail(const QString& requestId, const QString& code, const QString& message,
              const QJsonObject& details = {});
    void close();

    static QJsonObject objectSchema(const QJsonObject& properties = {},
                                    const QStringList& required = {});
    static bool validate(const QJsonValue& value, const QJsonObject& schema, int depth = 0);

    static constexpr int MaximumPendingRequests = 128;
    static constexpr int RetainedResults = 256;
    // Payloads are bounded so a page cannot stall the GUI thread with oversized documents.
    static constexpr int MaximumParametersBytes = 65536;
    static constexpr int MaximumCommandNameLength = 128;
    // Native schemas are only a few levels deep; deeper nesting is rejected.
    static constexpr int MaximumSchemaDepth = 16;
    // 2^53 - 1: request serials must remain exact JavaScript numbers.
    static constexpr quint64 MaximumRequestNumber = 9007199254740991ULL;

public slots:
    void execute(const QString& requestId, const QString& command, const QVariant& parameters);

signals:
    void requestFinished(const QString& requestId, const QJsonObject& result);
    void closed();

private:
    struct Command
    {
        QJsonObject schema;
        Handler handler;
        UBAPIHostProfiles allowedProfiles = UBAPIProfiles::All;
        int maxParametersBytes = MaximumParametersBytes;
    };

    bool complete(const QString& requestId, const QJsonObject& result);
    QJsonObject requestStatus(const QString& requestId) const;
    static QJsonObject errorResult(const QString& requestId, const QString& code,
                                   const QString& message, const QJsonObject& details = {});

    const QString mConnectionId;
    const UBAPIHostProfile mProfile;
    QHash<QString, Command> mCommands;
    QHash<QString, QJsonObject> mRequests;
    QQueue<QString> mFinishedRequests;
    quint64 mLastRequestNumber = 0;
    int mPendingRequests = 0;
    bool mStarted = false;
    bool mClosed = false;
};
