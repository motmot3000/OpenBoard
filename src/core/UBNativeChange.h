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

#include <QMetaType>
#include <QString>

/** Value provenance captured at an operation's native entry point. */
struct UBNativeChange
{
    enum class Origin { User, API, System };
    enum class Cause { Direct, Undo, Redo, Load, Reset };

    Origin origin = Origin::System;
    Cause cause = Cause::Direct;
    QString requestId;

    static UBNativeChange user(Cause cause = Cause::Direct)
    {
        return {Origin::User, cause, {}};
    }

    static UBNativeChange api(const QString& requestId, Cause cause = Cause::Direct)
    {
        return {Origin::API, cause, requestId};
    }

    static UBNativeChange system(Cause cause = Cause::Direct)
    {
        return {Origin::System, cause, {}};
    }
};

Q_DECLARE_METATYPE(UBNativeChange)

/** How an operation ended; cancelling a dialog is not a success. */
enum class UBNativeOutcome
{
    Succeeded,
    Cancelled,
    Failed
};

// Synchronous native UI signals inherit the initiating operation across API bridges.
class UBNativeChangeScope final
{
public:
    explicit UBNativeChangeScope(const UBNativeChange& change) : mPrevious(current()) { current() = change; }
    ~UBNativeChangeScope() { current() = mPrevious; }
    UBNativeChangeScope(const UBNativeChangeScope&) = delete;
    UBNativeChangeScope& operator=(const UBNativeChangeScope&) = delete;
    static UBNativeChange& current()
    {
        static thread_local UBNativeChange change = UBNativeChange::user();
        return change;
    }
private:
    UBNativeChange mPrevious;
};
