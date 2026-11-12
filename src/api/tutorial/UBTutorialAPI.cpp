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

#include "api/tutorial/UBTutorialAPI.h"

#include "api/core/UBAPIValue.h"
#include "board/UBBoardController.h"
#include "board/UBBoardView.h"
#include "board/UBDrawingController.h"
#include "core/UBApplication.h"
#include "core/UBNativeChange.h"
#include "core/UBSettings.h"
#include "domain/UBGraphicsScene.h"
#include "domain/UBGraphicsWidgetItem.h"
#include "gui/UBMainWindow.h"
#include "gui/UBUiTargetRegistry.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonValue>
#include <QMouseEvent>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>
#include <QUuid>

using namespace UBAPIValue;

UBTutorialAPI::UBTutorialAPI(UBUiTargetRegistry* registry, QObject* parent)
    : UBAPIRequestDispatcher(parent)
    , mRegistry(registry)
{
    Q_ASSERT(mRegistry);
    registerCommands();

    connect(mRegistry, &UBUiTargetRegistry::targetsChanged, this, [this](const QStringList& targetIds) {
        if (mSubscriptions.isEmpty())
            return;
        for (auto it = mSubscriptions.constBegin(); it != mSubscriptions.constEnd(); ++it) {
            QStringList modified;
            for (const QString& targetId : targetIds) {
                if (it.value().contains(targetId))
                    modified.append(targetId);
            }
            if (modified.isEmpty())
                continue;
            publish("uiTargetsChanged", QJsonObject{{"subscriptionId", it.key()},
                                                    {"surfaceId", mRegistry->surfaceId()},
                                                    {"geometryRevision", static_cast<double>(mRegistry->geometryRevision())},
                                                    {"targets", descriptions(modified)}});
        }
    });
    connect(mRegistry, &UBUiTargetRegistry::surfaceChanged, this, [this] {
        publish("uiSurfaceChanged", mRegistry->surface());
    });
}

void UBTutorialAPI::setLayoutSink(LayoutSink sink)
{
    mLayoutSink = std::move(sink);
}

void UBTutorialAPI::updateWatchedTargets()
{
    QStringList targetIds;
    for (const QStringList& subscription : mSubscriptions)
        for (const QString& targetId : subscription)
            if (!targetIds.contains(targetId))
                targetIds.append(targetId);

    if (targetIds.isEmpty())
        mRegistry->unwatch();
    else
        mRegistry->watch(targetIds);
}

QJsonObject UBTutorialAPI::capabilities() const
{
    return QJsonObject{{"version", "1.0.0"},
                       {"surfaces", QJsonArray{mRegistry->surface()}},
                       {"targetKinds", QJsonArray{"widget"}},
                       {"inputs", QJsonArray{"mouse", "stylus", "touch"}},
                       {"rendering", QJsonObject{{"mode", "visibleRegions"}, {"transparent", true}, {"veil", false}}},
                       {"library", QJsonObject{{"name", "@sjmc11/tourguidejs"}, {"version", "0.0.27"}}}};
}

QJsonObject UBTutorialAPI::descriptor(const QString& targetId) const
{
    return mRegistry->target(targetId);
}

QJsonArray UBTutorialAPI::descriptions(const QStringList& targetIds) const
{
    QJsonArray array;
    for (const QString& targetId : targetIds) {
        const QJsonObject description = descriptor(targetId);
        if (!description.isEmpty())
            array.append(description);
    }
    return array;
}

QString UBTutorialAPI::progressKey(const QString& tutorialId)
{
    static const QRegularExpression valid(QStringLiteral("^[a-z0-9]+(-[a-z0-9]+)*$"));
    if (tutorialId.size() > 64 || !valid.match(tutorialId).hasMatch())
        return {};
    return QStringLiteral("Tutorials/") + tutorialId + QStringLiteral("/progress");
}

QJsonObject UBTutorialAPI::publish(const QString& type, const QJsonObject& data)
{
    if (isClosed())
        return {};
    QJsonObject event{{"type", type},
                      {"sequence", static_cast<double>(++mSequence)},
                      {"sessionId", QJsonValue::Null},
                      {"attemptId", QJsonValue::Null},
                      {"origin", "system"},
                      {"cause", "direct"},
                      {"requestId", QJsonValue::Null},
                      {"data", data}};
    emit eventPublished(event);
    return event;
}

void UBTutorialAPI::registerCommands()
{
    registerCommand("getCapabilities", objectSchema(), [this](const QString& id, const QJsonObject&) {
        finish(id, capabilities());
    });

    registerCommand("getUiTargets", objectSchema(), [this](const QString& id, const QJsonObject&) {
        QJsonArray targets = mRegistry->catalog();
        for (int index = 0; index < targets.size(); ++index) {
            QJsonObject entry = targets.at(index).toObject();
            const QJsonObject description = descriptor(entry.value("targetId").toString());
            entry.insert("available", description.value("available"));
            if (!description.value("reason").toString().isEmpty())
                entry.insert("reason", description.value("reason"));
            targets.replace(index, entry);
        }
        finish(id, QJsonObject{{"sequence", static_cast<double>(mSequence)},
                               {"surface", mRegistry->surface()},
                               {"targets", targets}});
    });

    registerCommand("getUiTarget", objectSchema({{"targetId", string()}}, {"targetId"}),
        [this](const QString& id, const QJsonObject& args) {
            const QString targetId = args.value("targetId").toString();
            const QJsonObject description = descriptor(targetId);
            if (description.isEmpty()) {
                fail(id, "NOT_FOUND", "The UI target is not part of the guidance catalog.",
                     QJsonObject{{"targetId", targetId}});
                return;
            }
            finish(id, QJsonObject{{"sequence", static_cast<double>(mSequence)},
                                   {"surface", mRegistry->surface()},
                                   {"target", description}});
        });

    registerCommand("watchUiTargets", objectSchema({{"targetIds", stringArray()}, {"surfaceId", string()}},
                                                      {"targetIds", "surfaceId"}),
        [this](const QString& id, const QJsonObject& args) {
            if (args.value("surfaceId").toString() != mRegistry->surfaceId()) {
                fail(id, "CONTEXT_CHANGED", "The requested guidance surface is not the active surface.");
                return;
            }
            QStringList targetIds;
            const QJsonArray requested = args.value("targetIds").toArray();
            for (const QJsonValue& value : requested) {
                const QString targetId = value.toString();
                if (descriptor(targetId).isEmpty()) {
                    fail(id, "NOT_FOUND", "The UI target is not part of the guidance catalog.",
                         QJsonObject{{"targetId", targetId}});
                    return;
                }
                if (!targetIds.contains(targetId))
                    targetIds.append(targetId);
            }
            const QString subscriptionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
            mSubscriptions.insert(subscriptionId, targetIds);
            updateWatchedTargets();
            finish(id, QJsonObject{{"subscriptionId", subscriptionId},
                                   {"sequence", static_cast<double>(mSequence)},
                                   {"surface", mRegistry->surface()},
                                   {"targets", descriptions(targetIds)}});
        });

    registerCommand("unwatchUiTargets", objectSchema({{"subscriptionId", string()}}, {"subscriptionId"}),
        [this](const QString& id, const QJsonObject& args) {
            const QString subscriptionId = args.value("subscriptionId").toString();
            const bool released = mSubscriptions.remove(subscriptionId) > 0;
            if (released)
                updateWatchedTargets();
            finish(id, QJsonObject{{"subscriptionId", subscriptionId}, {"released", released}});
        });

    // Progress lives in the user settings, outside any document, and is tied
    // to the scenario version so that a changed scenario starts over.
    registerCommand("getProgress", objectSchema({{"tutorialId", string()}, {"version", number()}},
                                                {"tutorialId", "version"}),
        [this](const QString& id, const QJsonObject& args) {
            const QString key = progressKey(args.value("tutorialId").toString());
            if (key.isEmpty()) {
                fail(id, "INVALID_ARGUMENT", "The tutorial identifier is invalid.");
                return;
            }
            auto* settings = UBSettings::settings();
            const int version = args.value("version").toInt();
            const bool current = settings->value(key + "/version").toInt() == version;
            const QString stepId = current ? settings->value(key + "/stepId").toString() : QString();
            finish(id, QJsonObject{{"tutorialId", args.value("tutorialId")},
                                   {"version", version},
                                   {"stepId", stepId.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(stepId)},
                                   {"completed", current && settings->value(key + "/completed").toBool()}});
        });

    registerCommand("saveProgress", objectSchema({{"tutorialId", string()}, {"version", number()},
                                                 {"stepId", string()}, {"completed", boolean()}},
                                                {"tutorialId", "version", "stepId", "completed"}),
        [this](const QString& id, const QJsonObject& args) {
            const QString key = progressKey(args.value("tutorialId").toString());
            if (key.isEmpty()) {
                fail(id, "INVALID_ARGUMENT", "The tutorial identifier is invalid.");
                return;
            }
            auto* settings = UBSettings::settings();
            settings->setValue(key + "/version", args.value("version").toInt());
            settings->setValue(key + "/stepId", args.value("stepId").toString());
            settings->setValue(key + "/completed", args.value("completed").toBool());
            finish(id, QJsonObject{{"saved", true}});
        });

    registerCommand("clearProgress", objectSchema({{"tutorialId", string()}}, {"tutorialId"}),
        [this](const QString& id, const QJsonObject& args) {
            const QString key = progressKey(args.value("tutorialId").toString());
            if (key.isEmpty()) {
                fail(id, "INVALID_ARGUMENT", "The tutorial identifier is invalid.");
                return;
            }
            auto* settings = UBSettings::settings();
            for (const QString& field : {QStringLiteral("version"), QStringLiteral("stepId"), QStringLiteral("completed")})
                settings->setValue(key + "/" + field, QVariant());
            finish(id, QJsonObject{{"cleared", true}});
        });

    // A palette the learner opened during a step is closed when the lesson
    // moves on. Closed list: only the palettes a scenario designates.
    registerCommand("closePalette", objectSchema({{"targetId", enumeration({"palette.background"})}}, {"targetId"}),
        [this](const QString& id, const QJsonObject& args) {
            auto* window = UBApplication::mainWindow;
            if (!window) {
                fail(id, "UNAVAILABLE", "The main window is not available.");
                return;
            }
            const bool wasOpen = window->actionBackgrounds->isChecked();
            window->actionBackgrounds->setChecked(false);
            finish(id, QJsonObject{{"targetId", args.value("targetId")}, {"closed", wasOpen}});
        });

    // Pictures installed with OpenBoard that a lesson may put on its pages.
    // Closed list: an identifier, never a path, comes from the page.
    registerCommand("assetUrl", objectSchema({{"assetId", enumeration({"openboard-logo", "openboard-wordmark"})}}, {"assetId"}),
        [this](const QString& id, const QJsonObject& args) {
            QString path;
            if (args.value("assetId").toString() == QLatin1String("openboard-wordmark")) {
                // Bundled with the tutorial: copied out of the resources,
                // since the board only inserts local files.
                const QString bundled = QStringLiteral(":/tutorials/tuto/images/openboard-wordmark.png");
                path = UBSettings::userDataDirectory() + QStringLiteral("/tutorials/openboard-wordmark.png");
                if (QFileInfo(path).size() != QFileInfo(bundled).size()) {
                    QFile::remove(path);
                    QDir().mkpath(QFileInfo(path).absolutePath());
                    QFile::copy(bundled, path);
                }
            } else {
                path = UBSettings::settings()->applicationStartupHintsDirectory()
                    + QStringLiteral("/assets/hint1/openboard-main-logo.png");
            }
            if (!QFileInfo::exists(path)) {
                fail(id, "NOT_FOUND", "The picture is not installed.", QJsonObject{{"assetId", args.value("assetId")}});
                return;
            }
            finish(id, QJsonObject{{"assetId", args.value("assetId")}, {"url", QUrl::fromLocalFile(path).toString()}});
        });

    // Shows what a learner's finger does in an application of the page on
    // the board: the pointer hovers a point of the application, then presses
    // and releases. Closed: only applications (W3C widgets) of the active
    // page; (x, y) are coordinates inside the application.
    registerCommand("demoClick", objectSchema({{"objectId", string()}, {"x", number()}, {"y", number()}},
                                              {"objectId", "x", "y"}),
        [this](const QString& id, const QJsonObject& args) {
            auto* board = UBApplication::boardController;
            const auto scene = board ? board->activeScene() : nullptr;
            const QUuid objectId(args.value("objectId").toString());
            UBGraphicsWidgetItem* application = nullptr;
            if (scene && !objectId.isNull()) {
                for (QGraphicsItem* item : scene->items()) {
                    auto* candidate = dynamic_cast<UBGraphicsWidgetItem*>(item);
                    if (candidate && candidate->uuid() == objectId) {
                        application = candidate;
                        break;
                    }
                }
            }
            if (!application) {
                fail(id, "NOT_FOUND", "The application is not on the page shown on the board.");
                return;
            }
            UBBoardView* view = board->controlView();
            const QPointF local(args.value("x").toDouble(), args.value("y").toDouble());
            if (!view || !application->boundingRect().contains(local)) {
                fail(id, "OUT_OF_RANGE", "The point is outside the application.");
                return;
            }
            const QPoint position = view->mapFromScene(application->mapToScene(local));
            QPointer<QWidget> viewport = view->viewport();
            const auto send = [viewport, position](QEvent::Type type, Qt::MouseButton button, Qt::MouseButtons buttons) {
                if (!viewport)
                    return;
                QMouseEvent event(type, QPointF(position), QPointF(viewport->mapToGlobal(position)), button, buttons,
                                  Qt::NoModifier);
                QApplication::sendEvent(viewport, &event);
            };
            // Applications only receive clicks from the interaction tool:
            // it is lent for the gesture, then the learner's tool comes back.
            auto* drawing = UBDrawingController::drawingController();
            const int previousTool = drawing->stylusTool();
            const auto useTool = [drawing](int tool) {
                if (drawing->stylusTool() != tool)
                    drawing->setStylusTool(tool, UBNativeChange::system());
            };
            useTool(UBStylusTool::Play);
            send(QEvent::MouseMove, Qt::NoButton, Qt::NoButton);
            // Something else may change the tool while the pointer hovers:
            // the press takes the interaction tool again.
            QTimer::singleShot(450, viewport, [send, useTool] {
                useTool(UBStylusTool::Play);
                send(QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton);
            });
            // The answer comes once the click is complete, so that a caller
            // can chain what follows after it.
            QPointer<UBTutorialAPI> guard(this);
            const QJsonValue clicked = args.value("objectId");
            // Bound to the board, not to this bridge: even if the guide closes
            // meanwhile, the board gets its release and the learner's tool.
            QTimer::singleShot(560, viewport, [guard, id, clicked, send, useTool, previousTool] {
                send(QEvent::MouseButtonRelease, Qt::LeftButton, Qt::NoButton);
                useTool(previousTool);
                if (guard && !guard->isClosed())
                    guard->finish(id, QJsonObject{{"objectId", clicked}, {"clicked", true}});
            });
        });

    registerCommand("closeOverlay", objectSchema(), [this](const QString& id, const QJsonObject&) {
        // The response is written before the host tears the channel down.
        finish(id, QJsonObject{{"requested", true}});
        emit closeRequested();
    });

    const QJsonObject regionSchema = objectSchema({{"x", number()}, {"y", number()},
                                                   {"width", number()}, {"height", number()}},
                                                  {"x", "y", "width", "height"});
    registerCommand("setOverlayLayout", objectSchema({{"surfaceId", string()},
                                                      {"presentationRevision", number()},
                                                      {"geometryRevision", number()},
                                                      {"cssViewport", objectSchema({{"width", number()}, {"height", number()}})},
                                                      {"visibleRegions", QJsonObject{{"type", "array"}, {"items", regionSchema}}},
                                                      {"interactiveRegions", QJsonObject{{"type", "array"}, {"items", regionSchema}}}},
                                                     {"surfaceId", "visibleRegions", "interactiveRegions"}),
        [this](const QString& id, const QJsonObject& args) {
            if (args.value("surfaceId").toString() != mRegistry->surfaceId()) {
                fail(id, "CONTEXT_CHANGED", "The requested guidance surface is not the active surface.");
                return;
            }
            QRegion region;
            const QJsonArray rectangles = args.value("visibleRegions").toArray();
            for (const QJsonValue& value : rectangles) {
                const QJsonObject rectangle = value.toObject();
                region += QRegion(QRect(qRound(rectangle.value("x").toDouble()),
                                        qRound(rectangle.value("y").toDouble()),
                                        qRound(rectangle.value("width").toDouble()),
                                        qRound(rectangle.value("height").toDouble())));
            }
            if (mLayoutSink && !mLayoutSink(region)) {
                fail(id, "UNAVAILABLE", "The overlay input regions could not be applied.");
                return;
            }
            ++mLayoutRevision;
            finish(id, QJsonObject{{"layoutRevision", static_cast<double>(mLayoutRevision)},
                                   {"applied", true},
                                   {"surfaceId", mRegistry->surfaceId()}});
        });
}