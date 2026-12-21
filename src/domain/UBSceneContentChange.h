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

#include <QPointer>

#include "UBGraphicsScene.h"

// A synchronous native edit boundary. Asynchronous work must enter this scope
// only when committing to its previously validated target scene.
class UBSceneContentChange final
{
public:
    explicit UBSceneContentChange(UBGraphicsScene* scene, const UBNativeChange& change = {},
                                  UBGraphicsScene::ContentGesture gesture = UBGraphicsScene::ContentGesture::None)
        : mScene(scene)
    {
        if (mScene)
            mScene->beginContentChange(change, gesture);
    }

    ~UBSceneContentChange()
    {
        if (mScene)
            mScene->endContentChange();
    }

    UBSceneContentChange(const UBSceneContentChange&) = delete;
    UBSceneContentChange& operator=(const UBSceneContentChange&) = delete;

private:
    QPointer<UBGraphicsScene> mScene;
};
