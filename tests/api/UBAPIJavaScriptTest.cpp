/* Copyright (C) 2026 OpenBoard contributors. GPLv3 with the OpenSSL linking exception. */

#include <QFile>
#include <QJSEngine>
#include <QtTest>

#include <memory>

class UBAPIJavaScriptTest : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<QJSEngine> mEngine;

    void evaluate(const QString& source)
    {
        const QJSValue value = mEngine->evaluate(source);
        QVERIFY2(!value.isError(), qPrintable(value.toString() + '\n' + value.property("stack").toString()));
    }

    void load(const QString& file)
    {
        QFile source(":/api-tests/" + file);
        QVERIFY(source.open(QIODevice::ReadOnly));
        evaluate(QString::fromUtf8(source.readAll()));
    }

    void verifyCompletion()
    {
        QTRY_VERIFY(mEngine->globalObject().property("testDone").toBool());
        const QString failure = mEngine->globalObject().property("testFailure").toString();
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
    }

private slots:
    void init()
    {
        mEngine = std::make_unique<QJSEngine>();
        load("bootstrap.js");
        load("openboard-api.js");
    }

    void publishesReadinessBeforeConnecting()
    {
        evaluate(R"JS(
            assert(typeof openboardReady.then === "function", "Readiness is not installed early");
            assert(window.openboard === undefined, "Facade published before initialization");
            var native = nativeBridge();
            __openboardIntegration.connect(native);
            check(openboardReady, function (error, services) {
                assert(!error, "Initialization rejected");
                assert(services.openboard === window.openboard, "Facade mismatch");
                assert(services.tutorial === null && window.tutorial === undefined, "Premature tutorial exposure");
                assert(Object.isFrozen(services.openboard), "Facade is mutable");
                assert(timers.size === 0, "Initialization timer was not cleared");
            });
        )JS");
        verifyCompletion();
    }

    void connectsResultsBeforeDispatch()
    {
        evaluate(R"JS(
            var native = nativeBridge();
            native.execute = function (id) {
                native.requestFinished.send(id, {ok: true, requestId: id, data: {tool: "pen"}});
            };
            __openboardIntegration.connect(native);
            check(openboardReady.then(function (services) { return services.openboard.getState(); }), function (error, result) {
                assert(!error && result.ok && result.data.tool === "pen", "Synchronous native completion was lost");
                assert(timers.size === 0, "Request timer was not cleared");
            });
        )JS");
        verifyCompletion();
    }

    void correlatesOutOfOrderAndDuplicateResults()
    {
        evaluate(R"JS(
            var native = nativeBridge();
            __openboardIntegration.connect(native);
            check(openboardReady.then(function (services) {
                var first = services.openboard.getState();
                var second = services.openboard.getState();
                native.answer(1, "second");
                native.answer(1, "duplicate");
                native.answer(0, "first");
                return Promise.all([first, second]);
            }), function (error, results) {
                assert(!error && results[0].data === "first" && results[1].data === "second", "Incorrect result correlation");
                assert(results[0].requestId !== results[1].requestId, "Identifiers were reused");
            });
        )JS");
        verifyCompletion();
    }

    void timeoutDoesNotRetryOrCancel()
    {
        evaluate(R"JS(
            var native = nativeBridge();
            __openboardIntegration.connect(native);
            check(openboardReady.then(function (services) {
                var request = services.openboard.setTool({tool: "pen"});
                expire(60000);
                native.answer(0, "late completion");
                return request;
            }), function (error) {
                assert(error && error.code === "REQUEST_TIMEOUT", "Timeout was not distinguished from a native result");
                assert(error.requestId === native.requests[0].id, "Cannot inspect timed-out request");
                assert(native.requests.length === 1, "Mutation was retried or cancelled implicitly");
            });
        )JS");
        verifyCompletion();
    }

    void closeRejectsPendingAndFutureCalls()
    {
        evaluate(R"JS(
            var native = nativeBridge();
            __openboardIntegration.connect(native);
            check(openboardReady.then(function (services) {
                var request = services.openboard.getState();
                native.closed.send();
                return Promise.all([
                    request.catch(function (error) { return error.code; }),
                    services.openboard.getState().catch(function (error) { return error.code; })
                ]);
            }), function (error, results) {
                assert(!error && results[0] === "CONTEXT_CLOSED" && results[1] === "CONTEXT_CLOSED", "Closed transport accepted requests");
                assert(native.requests.length === 1 && timers.size === 0, "Close did not clean up requests");
            });
        )JS");
        verifyCompletion();
    }

    void invalidBridgeRejectsReadiness()
    {
        evaluate(R"JS(
            check(openboardReady, function (error) {
                assert(error && error.code === "INITIALIZATION_ERROR", "Missing bridge was not reported");
            });
            __openboardIntegration.connect(null);
        )JS");
        verifyCompletion();
    }

    void initializationTimeoutIsExplicit()
    {
        evaluate(R"JS(
            check(openboardReady, function (error) {
                assert(error && error.code === "INITIALIZATION_TIMEOUT", "Initialization remained pending");
            });
            expire(10000);
        )JS");
        verifyCompletion();
    }

    void copiesArgumentsAndRejectsNonJsonValues()
    {
        evaluate(R"JS(
            var native = nativeBridge();
            __openboardIntegration.connect(native);
            check(openboardReady.then(function (services) {
                var parameters = {tool: "pen"};
                var request = services.openboard.setTool(parameters);
                parameters.tool = "marker";
                assert(native.requests[0].parameters.tool === "pen", "Caller mutated an accepted request");
                native.answer(0, "done");
                return Promise.all([
                    services.openboard.setTool({tool: NaN}),
                    services.openboard.setTool({tool: Infinity}),
                    services.openboard.setTool({extra: undefined}),
                    services.openboard.setTool({tool: function () {}})
                ]);
            }), function (error, results) {
                assert(!error && results.every(function (result) { return !result.ok && result.error.code === "INVALID_ARGUMENT"; }), "Non-JSON arguments were silently normalized");
                assert(native.requests.length === 1, "Invalid requests reached native code");
            });
        )JS");
        verifyCompletion();
    }

    void subscriptionsAreIndependentAndIdempotent()
    {
        evaluate(R"JS(
            var native = nativeBridge();
            __openboardIntegration.connect(native);
            check(openboardReady.then(function (services) {
                var values = [];
                var handler = function (event) { values.push(event.data.value); event.data.value = "changed"; };
                var first = services.openboard.onEvent(handler);
                var second = services.openboard.onEvent(handler);
                native.eventPublished.send({data: {value: "original"}});
                first(); first();
                native.eventPublished.send({data: {value: "remaining"}});
                second();
                native.eventPublished.send({data: {value: "unsubscribed"}});
                assert(values.join(",") === "original,original,remaining", "Subscribers interfere with one another");
                services.openboard.onEvent(function () { throw new Error("subscriber error"); });
                services.openboard.onEvent(function () { values.push("survived"); });
                native.eventPublished.send({});
                assert(values[3] === "survived" && reportedErrors.length === 1, "Subscriber failure interrupted delivery");
            }), function (error) { assert(!error, error && error.message); });
        )JS");
        verifyCompletion();
    }

    void filtersEventsByType()
    {
        evaluate(R"JS(
            var native = nativeBridge();
            __openboardIntegration.connect(native);
            check(openboardReady.then(function (services) {
                var types = [];
                var unsubscribe = services.openboard.onEvent(["toolChanged", "objectCreated"], function (event) { types.push(event.type); });
                ["toolChanged", "objectChanged", "objectCreated"].forEach(function (type) { native.eventPublished.send({type: type}); });
                unsubscribe();
                native.eventPublished.send({type: "toolChanged"});
                assert(types.join(",") === "toolChanged,objectCreated", "Event types were not filtered");
                [[[], function () {}], [["toolChanged", 1], function () {}], ["toolChanged", function () {}], [["toolChanged"], null]].forEach(function (args) {
                    var rejected = false;
                    try { services.openboard.onEvent(args[0], args[1]); } catch (error) { rejected = error instanceof TypeError; }
                    assert(rejected, "An invalid subscription was accepted");
                });
            }), function (error) { assert(!error, error && error.message); });
        )JS");
        verifyCompletion();
    }

    void asyncApiConnectsBridgeWithoutExposingWindowChannel()
    {
        mEngine = std::make_unique<QJSEngine>();
        load("bootstrap.js");
        load("openboard-api.js");
        evaluate(R"JS(
            var channelCount = 0;
            var native = nativeBridge();
            var qt = {webChannelTransport: {}};
            function QWebChannel(transport, initialized) {
                ++channelCount;
                initialized({objects: {openboardBridge: native}});
            }
        )JS");
        load("asyncAPI.js");
        evaluate(R"JS(
            check(openboardReady, function (error, services) {
                assert(!error && services.openboard === window.openboard, "Bridge failed to initialize via asyncAPI");
                assert(channelCount === 1, "Expected exactly one QWebChannel");
                assert(window.channel === undefined, "Legacy window.channel must not be exposed");
                assert(window.sankore === undefined && window.widget === undefined, "Legacy compat leaked without sankore-compat.js");
                assert(window.__openboardTestHost === undefined, "TestHost hook leaked without testHost object");
            });
        )JS");
        verifyCompletion();
    }

    void sankoreCompatPreloadsSynchronouslyAndTranslatesCalls()
    {
        mEngine = std::make_unique<QJSEngine>();
        load("bootstrap.js");
        load("openboard-api.js");
        evaluate(QStringLiteral(
            "window.__openboardPreload = {"
            "  language: 'fr-CH', theme: 'dark', hasWidget: true, allowWebOverlay: true,"
            "  widgetRootUrl: 'file:///tmp/demo.wgt',"
            "  widgetContext: { widgetId: 'w-1', id: 'http://uniboard.mnemis.com/widgets/htmleditor',"
            "    name: 'Html Editor', version: '2.0', description: 'Desc', author: 'DIP',"
            "    authorEmail: 'info@example.org', authorHref: 'https://example.org', width: 542, height: 350 },"
            "  widgetData: { saved: 'initial' }"
            "};"));
        load("sankore-compat.js");
        load("sankore-compat-test.js");
        verifyCompletion();
    }

    void sankoreCompatHidesWidgetAndWebOverlayWhenNotPermitted()
    {
        mEngine = std::make_unique<QJSEngine>();
        load("bootstrap.js");
        load("openboard-api.js");
        evaluate(R"JS(
            window.__openboardPreload = {
                language: "en-US",
                theme: "light",
                hasWidget: false,
                allowWebOverlay: false
            };
        )JS");
        load("sankore-compat.js");
        evaluate(R"JS(
            assert(window.sankore.lang === "en-US", "Language preload failed");
            assert(window.widget === undefined, "window.widget should not be exposed for non-widget hosts");
            assert(window.sankore.showWebPage === undefined && window.sankore.hideWebPage === undefined,
                "Web overlay helpers should not be exposed when allowWebOverlay is false");
        )JS");
    }
};

QTEST_GUILESS_MAIN(UBAPIJavaScriptTest)
#include "UBAPIJavaScriptTest.moc"
