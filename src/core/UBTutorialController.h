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

#include <memory>

#include <QObject>
#include <QPointer>
#include <QString>

class UBDocumentProxy;
class UBUiTargetRegistry;
class UBTutorialOverlay;

/**
 * Owns the guided tutorial session.
 *
 * The tutorial never works in the learner's own document: starting a session
 * remembers the displayed document, page and tool, then opens a dedicated
 * tutorial document that is kept between sessions so a paused lesson can be
 * resumed. Leaving the session, whatever the reason, restores the learner's
 * context.
 */
class UBTutorialController final : public QObject
{
    Q_OBJECT

public:
    explicit UBTutorialController(QObject* parent = nullptr);
    ~UBTutorialController() override;

    bool start();
    void stop();
    bool isActive() const;
    UBTutorialOverlay* overlay() const;

signals:
    void started(bool success, const QString& message);
    void stopped();

private:
    struct UserContext
    {
        std::shared_ptr<UBDocumentProxy> document;
        int pageIndex = 0;
        int tool = -1;
    };

    bool openSession();
    void closeSession();
    std::shared_ptr<UBDocumentProxy> tutorialDocument();

    UBUiTargetRegistry* mRegistry = nullptr;
    QPointer<UBTutorialOverlay> mOverlay;
    UserContext mUserContext;
    bool mSessionOpen = false;
};
