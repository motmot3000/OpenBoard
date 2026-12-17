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

#include <QPointer>
#include <QSizeF>
#include <QString>

#include <functional>

class UBGraphicsWidgetItem;
class UBWebEngineView;

/**
 * @brief Native widget binding passed by a host view to its UBOpenBoardAPI instance.
 *
 * All Qt object references are guarded by QPointer so widget teardown, scene
 * reloads, or tool-mode transitions can never leave dangling pointers inside
 * the API bridge.
 */
struct UBAPIWidgetHost
{
    QPointer<UBGraphicsWidgetItem> widgetItem;      ///< Underlying widget item (null for non-widget views).
    QPointer<UBWebEngineView> webView;              ///< View currently displaying the widget (board or tool view).
    QString placement;                              ///< "page" or "tool" when hosted as a widget.
    std::function<void(const QSizeF&)> resizeHost;  ///< Optional host resize callback (e.g. UBToolWidget frame).
};
