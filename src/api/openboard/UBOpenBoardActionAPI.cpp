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
#include "api/core/UBAPIValue.h"
#include "api/core/UBAPIWorkScope.h"
#include "core/UBApplication.h"
#include "gui/UBMainWindow.h"

#include <QFileDialog>
#include <QPointer>

QJsonObject UBOpenBoardAPI::actionCapabilities() const
{
    QJsonObject actions;
    for (auto it = mActions.constBegin(); it != mActions.constEnd(); ++it)
    {
        if (!it.value().allowedProfiles.testFlag(hostProfile()))
        {
            continue;
        }
        QJsonObject descriptor{{"parameters", it.value().schema}};
        if (!it.value().result.isEmpty())
            descriptor.insert("result", it.value().result);
        descriptor.insert("availability", it.value().availability
                          ? it.value().availability()
                          : QJsonObject{{"supported", true}, {"available", true}});
        actions.insert(it.key(), descriptor);
    }
    return actions;
}

void UBOpenBoardAPI::registerAction(const QString& name, QJsonObject schema, Handler handler,
                                    QJsonObject result, std::function<QJsonObject()> availability,
                                    UBAPIHostProfiles allowedProfiles)
{
    Action action;
    action.schema = std::move(schema);
    action.result = std::move(result);
    action.availability = std::move(availability);
    action.handler = std::move(handler);
    action.allowedProfiles = allowedProfiles;
    mActions.insert(name, action);
}

QJsonArray UBOpenBoardAPI::workFolders() const
{
    QJsonArray result;
    const auto folders = mScope->folders();
    for (auto it = folders.constBegin(); it != folders.constEnd(); ++it)
        if (mScope->folder(it.key()).isValid())
            result.append(QJsonObject{{"folderId", it.key()}, {"name", it.value().data().toString()}});
    return result;
}

void UBOpenBoardAPI::registerActionCommands()
{
    registerDocumentActions();
    registerLibraryActions();
    registerIntegrationActions();
    registerWidgetActions();
    registerCommand("triggerAction", objectSchema({{"actionId", UBAPIValue::string()},
        {"parameters", QJsonObject{{"type", "object"}, {"additionalProperties", true}}}}, {"actionId", "parameters"}),
        [this](const QString& id, const QJsonObject& args) {
        const QString name = args.value("actionId").toString();
        if (!mActions.contains(name)) { fail(id, "UNSUPPORTED", "Unknown action."); return; }
        const auto action = mActions.value(name);
        if (!action.allowedProfiles.testFlag(hostProfile()))
        {
            fail(id, "PERMISSION_DENIED", "This host profile is not allowed to trigger that action.",
                 {{"actionId", name}, {"hostProfile", UBAPIProfiles::name(hostProfile())}});
            return;
        }
        const auto parameters = args.value("parameters").toObject();
        if (!validate(parameters, action.schema)) { fail(id, "INVALID_ARGUMENT", "Invalid action parameters."); return; }
        if (!mScope->isValid()) { fail(id, "CONTEXT_CHANGED", "The work scope is closed."); return; }
        if (action.availability) {
            const QJsonObject availability = action.availability();
            if (!availability.value("available").toBool(true)) {
                fail(id, "UNAVAILABLE", availability.value("reason").toString("The action is currently unavailable."));
                return;
            }
        }
        QJsonObject target = context();
        for (const QString& key : {QString("documentId"), QString("pageId")})
            if (parameters.contains(key)) target.insert(key, parameters.value(key));
        target.insert("action", name);
        mActionRequests.insert(id, target);
        UBNativeChangeScope origin(UBNativeChange::api(id));
        action.handler(id, parameters);
    }, UBAPIProfiles::Metadata);
    connect(this, &UBAPIRequestDispatcher::requestFinished, this, [this](const QString& id, const QJsonObject& result) {
        if (!mActionRequests.contains(id)) return;
        auto target = mActionRequests.take(id);
        const auto action = target.take("action").toString();
        auto outcome = UBNativeOutcome::Failed;
        if (result.value("ok").toBool())
        {
            outcome = UBNativeOutcome::Succeeded;
        }
        else if (result.value("error").toObject().value("code").toString() == "CANCELLED")
        {
            outcome = UBNativeOutcome::Cancelled;
        }
        publishOperation(action, outcome, result, UBNativeChange::api(id), target);
    });
}

void UBOpenBoardAPI::selectFile(const QString& id, bool save, const QString& filter,
                              const std::function<void(const QString&)>& complete)
{
    auto* dialog = new QFileDialog(UBApplication::mainWindow, save ? tr("Export document") : tr("Import file"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setAcceptMode(save ? QFileDialog::AcceptSave : QFileDialog::AcceptOpen);
    dialog->setFileMode(save ? QFileDialog::AnyFile : QFileDialog::ExistingFile);
    dialog->setNameFilter(filter);
    connect(this, &UBAPIRequestDispatcher::closed, dialog, &QDialog::reject);
    connect(this, &QObject::destroyed, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, this, [this, dialog, id, complete](int result) {
        if (isClosed()) return;
        if (!mScope->isValid()) { fail(id, "CONTEXT_CHANGED", "The work scope is closed."); return; }
        if (result != QDialog::Accepted || dialog->selectedFiles().isEmpty()) {
            fail(id, "CANCELLED", "The file dialog was cancelled."); return;
        }
        complete(dialog->selectedFiles().first());
    });
    dialog->open();
}
