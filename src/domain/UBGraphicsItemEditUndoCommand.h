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

#include "UBGraphicsShapeItem.h"
#include "UBUndoCommand.h"

#include <QFont>

class UBGraphicsScene;

// Removal commands detach rather than delete items, so these pointers remain valid
// while this command belongs to the board's undo stack.
class UBGraphicsItemEditUndoCommand final : public UBUndoCommand
{
public:
    struct State
    {
        explicit State(QGraphicsItem* item);
        void apply(QGraphicsItem* item) const;

        QPointF position;
        QTransform transform;
        QPointF origin;
        qreal rotation;
        qreal scale;
        QSizeF size;
        QFont font;
        QColor color;
        QColor darkColor;
        QColor lightColor;
        UBGraphicsShapeItem::Definition shape;
        qreal stackValue;
        bool locked;
    };

    UBGraphicsItemEditUndoCommand(QGraphicsItem* item, const State& before, bool textEdited);
    UBGraphicsItemEditUndoCommand(const QList<QGraphicsItem*>& items, const QList<State>& before);
    void undo() override;
    void redo() override;

private:
    QList<QGraphicsItem*> mItems;
    QList<State> mBefore;
    QList<State> mAfter;
    bool mTextEdited = false;
    bool mFirstRedo = true;
};
