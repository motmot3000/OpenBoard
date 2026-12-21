/*
 * Copyright (C) 2015-2026 Département de l'Instruction Publique (DIP-SEM)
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

#include <QFlags>
#include <QString>

/**
 * @brief Native host profile assigned to an API bridge instance.
 *
 * The profile is bound in C++ when the host creates the WebEngine view and
 * drives command/action authorization and getCapabilities() filtering.
 * Content pages can never select or escalate their own profile.
 */
enum class UBAPIHostProfile : unsigned int
{
    TestHost = 1u << 0,
    Tutorial = 1u << 1,
    WidgetPage = 1u << 2,
    WidgetTool = 1u << 3,
    WidgetHtml = 1u << 4,
    StartupHints = 1u << 5,
    LibrarySearch = 1u << 6
};

Q_DECLARE_FLAGS(UBAPIHostProfiles, UBAPIHostProfile)
Q_DECLARE_OPERATORS_FOR_FLAGS(UBAPIHostProfiles)

namespace UBAPIProfiles
{
    inline constexpr UBAPIHostProfiles All =
        UBAPIHostProfiles(UBAPIHostProfile::TestHost)
        | UBAPIHostProfile::Tutorial
        | UBAPIHostProfile::WidgetPage
        | UBAPIHostProfile::WidgetTool
        | UBAPIHostProfile::WidgetHtml
        | UBAPIHostProfile::StartupHints
        | UBAPIHostProfile::LibrarySearch;

    inline constexpr UBAPIHostProfiles Board =
        UBAPIHostProfiles(UBAPIHostProfile::TestHost)
        | UBAPIHostProfile::Tutorial
        | UBAPIHostProfile::WidgetPage
        | UBAPIHostProfile::WidgetTool
        | UBAPIHostProfile::WidgetHtml;

    inline constexpr UBAPIHostProfiles Internal =
        UBAPIHostProfiles(UBAPIHostProfile::TestHost)
        | UBAPIHostProfile::Tutorial;

    inline constexpr UBAPIHostProfiles Widgets =
        UBAPIHostProfiles(UBAPIHostProfile::WidgetPage)
        | UBAPIHostProfile::WidgetTool
        | UBAPIHostProfile::WidgetHtml;

    inline constexpr UBAPIHostProfiles WidgetCapable =
        Widgets | UBAPIHostProfile::TestHost;

    inline constexpr UBAPIHostProfiles Metadata =
        Board | UBAPIHostProfile::LibrarySearch;

    inline constexpr UBAPIHostProfiles WebOverlay =
        UBAPIHostProfiles(UBAPIHostProfile::WidgetHtml)
        | UBAPIHostProfile::TestHost;

    inline QString name(UBAPIHostProfile profile)
    {
        switch (profile)
        {
            case UBAPIHostProfile::TestHost:
                return QStringLiteral("test-host");
            case UBAPIHostProfile::Tutorial:
                return QStringLiteral("tutorial");
            case UBAPIHostProfile::WidgetPage:
                return QStringLiteral("widget-page");
            case UBAPIHostProfile::WidgetTool:
                return QStringLiteral("widget-tool");
            case UBAPIHostProfile::WidgetHtml:
                return QStringLiteral("widget-html");
            case UBAPIHostProfile::StartupHints:
                return QStringLiteral("startup-hints");
            case UBAPIHostProfile::LibrarySearch:
                return QStringLiteral("library-search");
        }
        return {};
    }
}
