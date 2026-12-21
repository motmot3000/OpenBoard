/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard, licensed under GPLv3 with the OpenSSL
 * linking exception. See the LICENSE file for the full license text.
 */

(function () {
    "use strict";

    const pending = new Map();
    const listeners = new Set();
    const requestTimeout = 60000;
    let bridge = null;
    let serial = 0;
    let stopped = false;
    let resolveReady;
    let rejectReady;

    window.openboardReady = new Promise(function (resolve, reject) {
        resolveReady = resolve;
        rejectReady = reject;
    });

    function transportError(code, message, requestId) {
        const error = new Error(message);
        error.name = "OpenBoardTransportError";
        error.code = code;
        if (requestId) {
            error.requestId = requestId;
        }
        return error;
    }

    function stop(code, message) {
        if (stopped) {
            return;
        }
        stopped = true;
        window.clearTimeout(initializationTimer);
        rejectReady(transportError(code, message));
        pending.forEach(function (request, id) {
            window.clearTimeout(request.timer);
            request.reject(transportError(code, message, id));
        });
        pending.clear();
        listeners.clear();
    }

    const initializationTimer = window.setTimeout(function () {
        stop("INITIALIZATION_TIMEOUT", "The native API did not initialize.");
    }, 10000);

    function invoke(command, parameters) {
        if (stopped) {
            return Promise.reject(transportError("CONTEXT_CLOSED", "The native API context is closed."));
        }
        if (serial === Number.MAX_SAFE_INTEGER) {
            stop("IDENTIFIER_EXHAUSTED", "Reload the host to create a new API context.");
            return Promise.reject(transportError("IDENTIFIER_EXHAUSTED", "Request identifiers are exhausted."));
        }
        const id = bridge.connectionId + ":" + (++serial);
        // Mirrors UBAPIRequestDispatcher::MaximumPendingRequests on the native side.
        if (pending.size >= 128) {
            return Promise.resolve({ok: false, requestId: id, error: {code: "BUSY", message: "Too many pending requests."}});
        }

        // Copy before dispatch so later caller mutations cannot change an accepted request.
        let value;
        try {
            value = JSON.parse(JSON.stringify(parameters === undefined ? {} : parameters, function (key, item) {
                if (item === undefined || typeof item === "function" || typeof item === "symbol"
                    || typeof item === "bigint" || (typeof item === "number" && !Number.isFinite(item))) {
                    throw new TypeError("A parameter is not a JSON value.");
                }
                return item;
            }));
        } catch (error) {
            return Promise.resolve({ok: false, requestId: id, error: {code: "INVALID_ARGUMENT", message: "Parameters must be JSON-serializable."}});
        }

        return new Promise(function (resolve, reject) {
            const timer = window.setTimeout(function () {
                pending.delete(id);
                // A timeout loses confirmation; it does not cancel or repeat the native operation.
                reject(transportError("REQUEST_TIMEOUT", "Native completion was not confirmed. Query getRequestStatus before taking further action.", id));
            }, requestTimeout);
            pending.set(id, {resolve: resolve, reject: reject, timer: timer});
            try {
                bridge.execute(id, command, value);
            } catch (error) {
                window.clearTimeout(timer);
                pending.delete(id);
                reject(transportError("TRANSPORT_ERROR", "The request could not be dispatched.", id));
            }
        });
    }

    window.__openboardIntegration = Object.freeze({
        connect: function (nativeBridge) {
            if (stopped || bridge) {
                return;
            }
            if (!nativeBridge || typeof nativeBridge.connectionId !== "string"
                || !Array.isArray(nativeBridge.commandNames) || typeof nativeBridge.execute !== "function"
                || !nativeBridge.requestFinished || typeof nativeBridge.requestFinished.connect !== "function"
                || !nativeBridge.closed || typeof nativeBridge.closed.connect !== "function"
                || !nativeBridge.eventPublished || typeof nativeBridge.eventPublished.connect !== "function") {
                stop("INITIALIZATION_ERROR", "The native API bridge is missing or incompatible.");
                return;
            }
            bridge = nativeBridge;

            // All result and event connections precede publication of the callable facade.
            bridge.requestFinished.connect(function (id, result) {
                const request = pending.get(id);
                if (!request) {
                    return;
                }
                if (!result || result.requestId !== id || typeof result.ok !== "boolean"
                    || (result.ok && !Object.prototype.hasOwnProperty.call(result, "data"))
                    || (!result.ok && (!result.error || typeof result.error.code !== "string"))) {
                    stop("PROTOCOL_ERROR", "The native API returned an invalid result.");
                    return;
                }
                window.clearTimeout(request.timer);
                pending.delete(id);
                request.resolve(result);
            });
            bridge.closed.connect(function () {
                stop("CONTEXT_CLOSED", "The native API context was closed.");
            });
            bridge.eventPublished.connect(function (event) {
                if (stopped) {
                    return;
                }
                Array.from(listeners).forEach(function (listener) {
                    try {
                        // Subscribers cannot alter the event received by other subscribers.
                        listener(JSON.parse(JSON.stringify(event)));
                    } catch (error) {
                        console.error("OpenBoard event handler failed", error);
                    }
                });
            });

            const facade = Object.create(null);
            facade.onEvent = function (types, handler) {
                let accepted = null;
                if (!Array.isArray(types)) {
                    handler = types;
                } else if (types.length === 0 || !types.every(function (type) { return typeof type === "string"; })) {
                    throw new TypeError("Event types must be a non-empty array of strings.");
                } else {
                    accepted = new Set(types);
                }
                if (typeof handler !== "function") {
                    throw new TypeError("An event handler must be a function.");
                }
                const listener = function (event) {
                    if (!accepted || accepted.has(event.type)) {
                        handler(event);
                    }
                };
                if (!stopped) {
                    listeners.add(listener);
                }
                return function () { listeners.delete(listener); };
            };
            bridge.commandNames.forEach(function (command) {
                if (!/^[a-z][A-Za-z0-9]*$/.test(command) || Object.prototype.hasOwnProperty.call(facade, command)) {
                    stop("PROTOCOL_ERROR", "The native API exposed an invalid command name.");
                    return;
                }
                facade[command] = function (parameters) { return invoke(command, parameters); };
            });
            if (!stopped) {
                window.clearTimeout(initializationTimer);
                window.openboard = Object.freeze(facade);
                resolveReady(Object.freeze({openboard: window.openboard, tutorial: null}));
            }
        },
        fail: function () {
            stop("INITIALIZATION_ERROR", "The native API transport could not be initialized.");
        }
    });

    window.addEventListener("pagehide", function () {
        stop("CONTEXT_CLOSED", "The API host was unloaded.");
    }, {once: true});
}());
