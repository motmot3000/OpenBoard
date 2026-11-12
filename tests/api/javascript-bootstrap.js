/* Copyright (C) 2026 OpenBoard contributors. GPLv3 with the OpenSSL linking exception. */
var window = this;
var testDone = false;
var testFailure = "";
var reportedErrors = [];
var console = {error: function (message) { reportedErrors.push(message); }};
var timers = new Map();
var nextTimer = 0;
var pageEvents = Object.create(null);
window.setTimeout = function (callback, delay) {
    timers.set(++nextTimer, {callback: callback, delay: delay});
    return nextTimer;
};
window.clearTimeout = function (id) { timers.delete(id); };
window.addEventListener = function (name, handler) { pageEvents[name] = handler; };

function assert(condition, message) {
    if (!condition) {
        throw new Error(message);
    }
}

function expire(delay) {
    Array.from(timers.entries()).forEach(function (entry) {
        if (entry[1].delay === delay) {
            timers.delete(entry[0]);
            entry[1].callback();
        }
    });
}

function signal() {
    var handlers = [];
    return {
        connect: function (handler) { handlers.push(handler); },
        send: function () {
            var args = arguments;
            handlers.forEach(function (handler) { handler.apply(null, args); });
        }
    };
}

function nativeBridge() {
    var bridge = {
        connectionId: "test-connection",
        commandNames: ["getState", "setTool", "getRequestStatus"],
        requestFinished: signal(),
        closed: signal(),
        eventPublished: signal(),
        requests: []
    };
    bridge.execute = function (id, command, parameters) {
        bridge.requests.push({id: id, command: command, parameters: parameters});
    };
    bridge.answer = function (index, data) {
        var id = bridge.requests[index].id;
        bridge.requestFinished.send(id, {ok: true, requestId: id, data: data});
    };
    return bridge;
}

function check(promise, verify) {
    promise.then(function (value) {
        verify(null, value);
        testDone = true;
    }, function (error) {
        verify(error);
        testDone = true;
    }).catch(function (error) {
        testFailure = error.message;
        testDone = true;
    });
}
