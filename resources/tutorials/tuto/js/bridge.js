/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard, licensed under GPLv3 with the OpenSSL
 * linking exception. See the LICENSE file for the full license text.
 */

/*
 * OpenBoard internal guidance bridge.
 *
 * Trusted internal host only. Wraps the native tutorialBridge QWebChannel
 * object with the same request/result envelope as the OpenBoard API facade:
 * structured results, correlated request ids, no automatic retry.
 */
(function () {
    "use strict";

    var pending = new Map();
    var handlers = [];
    var bridge = null;
    var serial = 0;
    var closed = false;

    function failure(message, code) {
        var error = new Error(message);
        if (code) {
            error.code = code;
        }
        return error;
    }

    function invoke(command, parameters) {
        if (closed) {
            return Promise.reject(failure("The guidance host was closed.", "CANCELLED"));
        }
        if (!bridge) {
            return Promise.reject(failure("The guidance bridge is not connected.", "UNAVAILABLE"));
        }
        if (pending.size >= 64) {
            return Promise.reject(failure("Too many pending guidance requests.", "BUSY"));
        }
        var requestId = bridge.connectionId + ":" + (++serial);
        return new Promise(function (resolve, reject) {
            var timer = setTimeout(function () {
                pending.delete(requestId);
                reject(failure("The guidance request timed out.", "REQUEST_TIMEOUT"));
            }, 15000);
            pending.set(requestId, { resolve: resolve, reject: reject, timer: timer });
            try {
                bridge.execute(requestId, command, JSON.parse(JSON.stringify(parameters || {})));
            } catch (error) {
                clearTimeout(timer);
                pending.delete(requestId);
                reject(error);
            }
        });
    }

    function connect(nativeBridge) {
        if (!nativeBridge || typeof nativeBridge.execute !== "function" || !nativeBridge.requestFinished) {
            return Promise.reject(failure("The native guidance bridge is unavailable.", "UNAVAILABLE"));
        }
        bridge = nativeBridge;
        nativeBridge.requestFinished.connect(function (requestId, result) {
            var entry = pending.get(requestId);
            if (!entry) {
                return;
            }
            pending.delete(requestId);
            clearTimeout(entry.timer);
            if (result && result.ok) {
                entry.resolve(result.data);
                return;
            }
            var error = result && result.error ? result.error : {};
            var rejected = failure(error.message || "The guidance request failed.", error.code || "INTERNAL_ERROR");
            rejected.details = error.details;
            entry.reject(rejected);
        });
        nativeBridge.closed.connect(function () {
            closed = true;
            pending.forEach(function (entry) {
                clearTimeout(entry.timer);
                entry.reject(failure("The guidance host was closed.", "CANCELLED"));
            });
            pending.clear();
        });
        if (nativeBridge.eventPublished && nativeBridge.eventPublished.connect) {
            nativeBridge.eventPublished.connect(function (event) {
                handlers.slice().forEach(function (handler) {
                    try {
                        handler(event);
                    } catch (error) {
                        console.error("OpenBoard guide event handler failed", error);
                    }
                });
            });
        }
        return Promise.resolve(true);
    }

    window.__tutorialIntegration = Object.freeze({
        connect: connect,
        invoke: invoke,
        onEvent: function (handler) {
            handlers.push(handler);
        }
    });
})();
