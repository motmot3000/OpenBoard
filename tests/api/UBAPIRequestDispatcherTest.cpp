/* Copyright (C) 2026 OpenBoard contributors. GPLv3 with the OpenSSL linking exception. */

#include <QJsonArray>
#include <QPointer>
#include <QSignalSpy>
#include <QtTest>

#include "api/core/UBAPIRequestDispatcher.h"

namespace
{
    QString requestId(const UBAPIRequestDispatcher& dispatcher, int number)
    {
        return dispatcher.connectionId() + ':' + QString::number(number);
    }

    QJsonObject result(const QSignalSpy& spy, int index = -1)
    {
        return spy.at(index < 0 ? spy.size() - 1 : index).at(1).value<QJsonObject>();
    }

    QString errorCode(const QJsonObject& value)
    {
        return value.value("error").toObject().value("code").toString();
    }
}

class UBAPIRequestDispatcherTest : public QObject
{
    Q_OBJECT

private slots:
    void validatesBeforeCallingHandler()
    {
        UBAPIRequestDispatcher dispatcher;
        QSignalSpy replies(&dispatcher, &UBAPIRequestDispatcher::requestFinished);
        int calls = 0;
        const auto schema = UBAPIRequestDispatcher::objectSchema({
            {"count", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 3}}},
            {"kind", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"a", "b"}}}}}, {"count", "kind"});
        QVERIFY(dispatcher.registerCommand("mutate", schema, [&](const QString& id, const QJsonObject& parameters)
        {
            ++calls;
            dispatcher.finish(id, parameters);
        }));

        const QList<QVariant> invalid{
            QVariantList{}, QVariant(), QVariantMap{},
            QVariantMap{{"count", -1}, {"kind", "a"}},
            QVariantMap{{"count", 4}, {"kind", "a"}},
            QVariantMap{{"count", 1.5}, {"kind", "a"}},
            QVariantMap{{"count", "1"}, {"kind", "a"}},
            QVariantMap{{"count", 1}, {"kind", "other"}},
            QVariantMap{{"count", 1}, {"kind", "a"}, {"extra", true}}
        };
        int serial = 0;
        for (const QVariant& parameters : invalid)
        {
            dispatcher.execute(requestId(dispatcher, ++serial), "mutate", parameters);
            QCOMPARE(errorCode(result(replies)), QString("INVALID_ARGUMENT"));
            QCOMPARE(calls, 0);
        }
        dispatcher.execute(requestId(dispatcher, ++serial), "mutate", QVariantMap{{"count", 2}, {"kind", "a"}});
        QCOMPARE(calls, 1);
        QVERIFY(result(replies).value("ok").toBool());
        QVERIFY(!dispatcher.registerCommand("lateRegistration", schema, [](const QString&, const QJsonObject&) {}));
    }

    void rejectsUnknownCommandAndForeignContext()
    {
        UBAPIRequestDispatcher dispatcher;
        UBAPIRequestDispatcher other;
        QSignalSpy replies(&dispatcher, &UBAPIRequestDispatcher::requestFinished);
        dispatcher.execute(requestId(other, 1), "getRequestStatus", QVariantMap{{"requestId", "unknown"}});
        QCOMPARE(errorCode(result(replies)), QString("INVALID_ARGUMENT"));
        dispatcher.execute(requestId(dispatcher, 1), "arbitrarySlot", QVariantMap{});
        QCOMPARE(errorCode(result(replies)), QString("UNSUPPORTED"));
        dispatcher.execute(dispatcher.connectionId() + ":02", "arbitrarySlot", QVariantMap{});
        QCOMPARE(errorCode(result(replies)), QString("INVALID_ARGUMENT"));
    }

    void tracksAsynchronousCompletionWithoutRepeatingMutations()
    {
        UBAPIRequestDispatcher dispatcher;
        QSignalSpy replies(&dispatcher, &UBAPIRequestDispatcher::requestFinished);
        int calls = 0;
        QVERIFY(dispatcher.registerCommand("deferred", dispatcher.objectSchema(),
                                           [&](const QString&, const QJsonObject&) { ++calls; }));
        const QString original = requestId(dispatcher, 1);
        dispatcher.execute(original, "deferred", QVariantMap{});
        dispatcher.execute(original, "deferred", QVariantMap{});
        QCOMPARE(calls, 1);
        QCOMPARE(replies.size(), 0);
        dispatcher.execute(requestId(dispatcher, 2), "getRequestStatus", QVariantMap{{"requestId", original}});
        QCOMPARE(result(replies).value("data").toObject().value("status").toString(), QString("pending"));

        QVERIFY(dispatcher.finish(original, QJsonObject{{"created", "object-id"}}));
        QVERIFY(!dispatcher.fail(original, "INTERNAL_ERROR", "Late callback"));
        dispatcher.execute(original, "deferred", QVariantMap{});
        QCOMPARE(calls, 1);
        QVERIFY(result(replies).value("ok").toBool());
        dispatcher.execute(requestId(dispatcher, 3), "getRequestStatus", QVariantMap{{"requestId", original}});
        const QJsonObject status = result(replies).value("data").toObject();
        QCOMPARE(status.value("status").toString(), QString("finished"));
        QCOMPARE(status.value("result").toObject().value("requestId").toString(), original);
    }

    void evictedResultsCannotBeReplayed()
    {
        UBAPIRequestDispatcher dispatcher;
        QSignalSpy replies(&dispatcher, &UBAPIRequestDispatcher::requestFinished);
        int calls = 0;
        QVERIFY(dispatcher.registerCommand("mutate", dispatcher.objectSchema(), [&](const QString& id, const QJsonObject&)
        {
            dispatcher.finish(id, ++calls);
        }));
        const int count = UBAPIRequestDispatcher::RetainedResults + 2;
        for (int i = 1; i <= count; ++i)
            dispatcher.execute(requestId(dispatcher, i), "mutate", QVariantMap{});
        QCOMPARE(calls, count);

        dispatcher.execute(requestId(dispatcher, 1), "mutate", QVariantMap{});
        QCOMPARE(calls, count);
        QCOMPARE(errorCode(result(replies)), QString("INVALID_ARGUMENT"));
        dispatcher.execute(requestId(dispatcher, count + 1), "getRequestStatus", QVariantMap{{"requestId", requestId(dispatcher, 1)}});
        QCOMPARE(result(replies).value("data").toObject().value("status").toString(), QString("unknown"));
    }

    void backPressureAndCloseTerminateEveryAcceptedRequest()
    {
        UBAPIRequestDispatcher dispatcher;
        QSignalSpy replies(&dispatcher, &UBAPIRequestDispatcher::requestFinished);
        QSignalSpy closed(&dispatcher, &UBAPIRequestDispatcher::closed);
        int calls = 0;
        QVERIFY(dispatcher.registerCommand("deferred", dispatcher.objectSchema(),
                                           [&](const QString&, const QJsonObject&) { ++calls; }));
        for (int i = 1; i <= UBAPIRequestDispatcher::MaximumPendingRequests + 1; ++i)
            dispatcher.execute(requestId(dispatcher, i), "deferred", QVariantMap{});
        QCOMPARE(calls, UBAPIRequestDispatcher::MaximumPendingRequests);
        QCOMPARE(replies.size(), 1);
        QCOMPARE(errorCode(result(replies)), QString("BUSY"));
        dispatcher.close();
        dispatcher.close();
        QCOMPARE(closed.size(), 1);
        QCOMPARE(replies.size(), UBAPIRequestDispatcher::MaximumPendingRequests + 1);
        for (int i = 1; i < replies.size(); ++i)
            QCOMPARE(errorCode(result(replies, i)), QString("CANCELLED"));
        QVERIFY(!dispatcher.finish(requestId(dispatcher, 1), QJsonObject{}));
        dispatcher.execute(requestId(dispatcher, 1000), "deferred", QVariantMap{});
        QCOMPARE(errorCode(result(replies)), QString("CONTEXT_CHANGED"));
        QCOMPARE(calls, UBAPIRequestDispatcher::MaximumPendingRequests);
    }

    void closingToleratesOwnerDestructionDuringCancellation()
    {
        QPointer<UBAPIRequestDispatcher> dispatcher = new UBAPIRequestDispatcher;
        QVERIFY(dispatcher->registerCommand("deferred", dispatcher->objectSchema(),
                                            [](const QString&, const QJsonObject&) {}));
        dispatcher->execute(requestId(*dispatcher, 1), "deferred", QVariantMap{});
        dispatcher->execute(requestId(*dispatcher, 2), "deferred", QVariantMap{});
        connect(dispatcher, &UBAPIRequestDispatcher::requestFinished, this, [&dispatcher]
        {
            delete dispatcher.data();
        });
        dispatcher->close();
        QVERIFY(dispatcher.isNull());
    }

    void enforcesHostProfilePermissionsAndCommandBounds()
    {
        UBAPIRequestDispatcher widgetDispatcher(nullptr, UBAPIHostProfile::WidgetPage);
        QSignalSpy replies(&widgetDispatcher, &UBAPIRequestDispatcher::requestFinished);
        int internalCalls = 0;
        int sharedCalls = 0;
        QVERIFY(widgetDispatcher.registerCommand("internalOnly", UBAPIRequestDispatcher::objectSchema(),
            [&](const QString& id, const QJsonObject&)
            {
                ++internalCalls;
                widgetDispatcher.finish(id, QJsonObject{});
            }, UBAPIProfiles::Internal));
        QVERIFY(widgetDispatcher.registerCommand("sharedCommand", UBAPIRequestDispatcher::objectSchema(),
            [&](const QString& id, const QJsonObject&)
            {
                ++sharedCalls;
                widgetDispatcher.finish(id, QJsonObject{});
            }, UBAPIProfiles::All));

        QVERIFY(!widgetDispatcher.commandNames().contains("internalOnly"));
        QVERIFY(!widgetDispatcher.commandSchemas().contains("internalOnly"));
        QVERIFY(widgetDispatcher.commandNames().contains("sharedCommand"));
        QVERIFY(widgetDispatcher.commandSchemas().contains("sharedCommand"));

        widgetDispatcher.execute(requestId(widgetDispatcher, 1), "internalOnly", QVariantMap{});
        QCOMPARE(errorCode(result(replies)), QString("PERMISSION_DENIED"));
        QCOMPARE(internalCalls, 0);

        widgetDispatcher.execute(requestId(widgetDispatcher, 2), "sharedCommand", QVariantMap{});
        QVERIFY(result(replies).value("ok").toBool());
        QCOMPARE(sharedCalls, 1);

        const QString oversized(UBAPIRequestDispatcher::MaximumCommandNameLength + 1, QLatin1Char('a'));
        widgetDispatcher.execute(requestId(widgetDispatcher, 3), oversized, QVariantMap{});
        QCOMPARE(errorCode(result(replies)), QString("INVALID_ARGUMENT"));

        // Verify minimal profiles (StartupHints, LibrarySearch) and nullable/custom-size schemas.
        UBAPIRequestDispatcher hintsDispatcher(nullptr, UBAPIHostProfile::StartupHints);
        QSignalSpy hintsReplies(&hintsDispatcher, &UBAPIRequestDispatcher::requestFinished);
        QVERIFY(hintsDispatcher.registerCommand("boardOnly", UBAPIRequestDispatcher::objectSchema(),
            [&](const QString& id, const QJsonObject&) { hintsDispatcher.finish(id, QJsonObject{}); },
            UBAPIProfiles::Board));
        QVERIFY(hintsDispatcher.registerCommand("nullablePayload",
            UBAPIRequestDispatcher::objectSchema({{"value", QJsonObject{{"type", "string"}, {"nullable", true}}}}, {"value"}),
            [&](const QString& id, const QJsonObject& args) { hintsDispatcher.finish(id, args); },
            UBAPIProfiles::All, 128 * 1024));

        QVERIFY(!hintsDispatcher.commandNames().contains("boardOnly"));
        hintsDispatcher.execute(requestId(hintsDispatcher, 1), "boardOnly", QVariantMap{});
        QCOMPARE(errorCode(result(hintsReplies)), QString("PERMISSION_DENIED"));

        hintsDispatcher.execute(requestId(hintsDispatcher, 2), "nullablePayload", QVariantMap{{"value", QVariant()}});
        QVERIFY(result(hintsReplies).value("ok").toBool());
        QVERIFY(result(hintsReplies).value("data").toObject().value("value").isNull());

        const QString largeValue(80 * 1024, QLatin1Char('x'));
        hintsDispatcher.execute(requestId(hintsDispatcher, 3), "nullablePayload", QVariantMap{{"value", largeValue}});
        QVERIFY(result(hintsReplies).value("ok").toBool());
    }
};

QTEST_GUILESS_MAIN(UBAPIRequestDispatcherTest)
#include "UBAPIRequestDispatcherTest.moc"
