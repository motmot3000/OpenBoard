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

#include "core/UBNativeChange.h"

#include <QUuid>
#include <functional>

class UBGraphicsScene;

struct UBPageMutationOptions
{
    QUuid expectedRevision;
    UBNativeChange change;
    std::function<bool()> isValid;
    // Completes a created page before it is saved and shown.
    std::function<void(UBGraphicsScene&)> prepareScene;

    bool accepts(const QUuid& revision) const
    {
        return (expectedRevision.isNull() || expectedRevision == revision) && (!isValid || isValid());
    }
};
