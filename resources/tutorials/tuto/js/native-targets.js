/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard, licensed under GPLv3 with the OpenSSL
 * linking exception. See the LICENSE file for the full license text.
 */

/*
 * Semantic native targets converted to DOM anchors for the OpenBoard guide.
 *
 * The native side owns target identity, availability and geometry. This file
 * only converts the announced logical-pixel rectangles into CSS pixels using
 * the actual host viewport, which is the reliable conversion even when the
 * WebEngine view is scaled or the screen has a non unit device ratio.
 */
(function () {
    "use strict";

    var anchors = new Map();
    var points = new Map();
    var pointOverrides = new Map();
    var rectOverrides = new Map();
    var dialogPoints = new Map();
    var container = document.getElementById("tutorial-anchors");
    var state = {
        surfaceId: null,
        surface: { width: 1, height: 1 },
        subscriptionId: null,
        targets: new Map()
    };

    function logicalToCss(rect) {
        var scaleX = window.innerWidth / Math.max(1, state.surface.width);
        var scaleY = window.innerHeight / Math.max(1, state.surface.height);
        return { x: rect.x * scaleX, y: rect.y * scaleY, width: rect.width * scaleX, height: rect.height * scaleY };
    }

    function cssToLogical(rect) {
        var scaleX = Math.max(1, state.surface.width) / Math.max(1, window.innerWidth);
        var scaleY = Math.max(1, state.surface.height) / Math.max(1, window.innerHeight);
        return { x: rect.x * scaleX, y: rect.y * scaleY, width: rect.width * scaleX, height: rect.height * scaleY };
    }

    function anchorFor(targetId) {
        var element = anchors.get(targetId);
        if (!element) {
            element = document.createElement("div");
            element.className = "tg-anchor";
            element.setAttribute("data-target-id", targetId);
            element.setAttribute("aria-hidden", "true");
            container.appendChild(element);
            anchors.set(targetId, element);
        }
        return element;
    }

    function pointFor(targetId) {
        var element = points.get(targetId);
        if (!element) {
            element = document.createElement("div");
            element.className = "tg-anchor";
            element.setAttribute("data-target-point-id", targetId);
            element.setAttribute("aria-hidden", "true");
            container.appendChild(element);
            points.set(targetId, element);
        }
        return element;
    }

    // A second, independent reference for TourGuide.js: the dialog anchor.
    // The presentation can put it where the bubble should land (for example
    // under a scene item) while the point anchor keeps marking the exact spot.
    function dialogFor(targetId) {
        var element = dialogPoints.get(targetId);
        if (!element) {
            element = document.createElement("div");
            element.className = "tg-anchor";
            element.setAttribute("data-target-dialog-id", targetId);
            element.setAttribute("aria-hidden", "true");
            container.appendChild(element);
            dialogPoints.set(targetId, element);
        }
        return element;
    }

    function placeDialogPoint(targetId, point) {
        var element = dialogFor(targetId);
        if (!point || !isFinite(point.x) || !isFinite(point.y)) {
            element.style.left = "-1000px";
            element.style.top = "-1000px";
            element.style.width = "0px";
            element.style.height = "0px";
            return;
        }
        // The dialog reference may carry a size: floating-ui then measures the
        // free space around that box and naturally picks the side where the
        // bubble does not cover the guided content.
        element.style.left = point.x + "px";
        element.style.top = point.y + "px";
        element.style.width = (isFinite(point.width) && point.width > 0 ? point.width : 0) + "px";
        element.style.height = (isFinite(point.height) && point.height > 0 ? point.height : 0) + "px";
    }

    function apply(target) {
        if (!target || !target.targetId) {
            return false;
        }
        state.targets.set(target.targetId, target);
        var element = anchorFor(target.targetId);
        var point = pointFor(target.targetId);
        var usable = target.available && target.visible && target.enabled && target.rect;
        element.setAttribute("data-state", usable ? "available" : (target.reason || "unavailable"));
        if (!usable) {
            element.style.width = "0px";
            element.style.height = "0px";
            point.style.left = "-1000px";
            point.style.top = "-1000px";
            return false;
        }
        // A caller that knows a better box (for example the exact place of a
        // scene item announced by the native API) can replace the announced
        // rectangle; everything, including the outline, then follows it.
        var rect = rectOverrides.get(target.targetId) || logicalToCss(target.rect);
        element.style.left = rect.x + "px";
        element.style.top = rect.y + "px";
        element.style.width = Math.max(1, rect.width) + "px";
        element.style.height = Math.max(1, rect.height) + "px";
        // Point anchor: a zero-size reference placed at the centre of the
        // target. TourGuide.js positions dialogs much better around a small
        // reference than around the whole board viewport. A caller that knows
        // a more precise spot (for example the exact place of a scene item)
        // can move that reference with setPointOverride.
        var override = pointOverrides.get(target.targetId);
        point.style.left = (override ? override.x : rect.x + rect.width / 2) + "px";
        point.style.top = (override ? override.y : rect.y + rect.height / 2) + "px";
        return true;
    }

    function applyAll(targets) {
        var applied = 0;
        (targets || []).forEach(function (target) {
            if (apply(target)) {
                applied += 1;
            }
        });
        return applied;
    }

    // Anchors are CSS px computed from two asynchronous sources: the surface
    // size (native events) and the page viewport (WebEngine resize). They may
    // arrive in either order, so re-apply every target when either changes.
    function reapplyAll() {
        state.targets.forEach(function (target) {
            apply(target);
        });
    }

    window.addEventListener("resize", reapplyAll);

    function removeDialogPoint(targetId) {
        var element = dialogPoints.get(targetId);
        if (element) {
            element.remove();
        }
        dialogPoints.delete(targetId);
    }

    window.__tutorialTargets = Object.freeze({
        get surfaceId() {
            return state.surfaceId;
        },
        get surface() {
            return state.surface;
        },
        get subscriptionId() {
            return state.subscriptionId;
        },
        setSurface: function (surface, surfaceId) {
            var previous = state.surface;
            state.surface = {
                width: Math.max(1, surface && surface.width ? surface.width : 1),
                height: Math.max(1, surface && surface.height ? surface.height : 1)
            };
            state.surfaceId = surfaceId || state.surfaceId;
            if (previous.width !== state.surface.width || previous.height !== state.surface.height) {
                reapplyAll();
            }
        },
        setSubscription: function (subscriptionId) {
            state.subscriptionId = subscriptionId || null;
        },
        element: function (targetId) {
            return anchors.get(targetId) || null;
        },
        pointElement: function (targetId) {
            return points.get(targetId) || null;
        },
        target: function (targetId) {
            return state.targets.get(targetId) || null;
        },
        setPointOverride: function (targetId, point) {
            if (!point || !isFinite(point.x) || !isFinite(point.y)) {
                pointOverrides.delete(targetId);
            } else {
                pointOverrides.set(targetId, { x: point.x, y: point.y });
            }
            var target = state.targets.get(targetId);
            if (target) {
                apply(target);
            }
            return pointOverrides.get(targetId) || null;
        },
        clearPointOverride: function (targetId) {
            pointOverrides.delete(targetId);
            var target = state.targets.get(targetId);
            if (target) {
                apply(target);
            }
        },
        pointOverride: function (targetId) {
            return pointOverrides.get(targetId) || null;
        },
        setRectOverride: function (targetId, rect) {
            if (!rect || !isFinite(rect.x) || !isFinite(rect.y) ||
                !isFinite(rect.width) || !isFinite(rect.height)) {
                rectOverrides.delete(targetId);
            } else {
                rectOverrides.set(targetId, { x: rect.x, y: rect.y, width: rect.width, height: rect.height });
            }
            var target = state.targets.get(targetId);
            if (target) {
                apply(target);
            }
            return rectOverrides.get(targetId) || null;
        },
        clearRectOverride: function (targetId) {
            rectOverrides.delete(targetId);
            var target = state.targets.get(targetId);
            if (target) {
                apply(target);
            }
        },
        rectOverride: function (targetId) {
            return rectOverrides.get(targetId) || null;
        },
        dialogElement: function (targetId) {
            return dialogPoints.has(targetId) ? dialogFor(targetId) : null;
        },
        setDialogPoint: function (targetId, point) {
            if (!point || !isFinite(point.x) || !isFinite(point.y)) {
                removeDialogPoint(targetId);
                return null;
            }
            var stored = { x: point.x, y: point.y };
            if (isFinite(point.width) && point.width > 0) {
                stored.width = point.width;
            }
            if (isFinite(point.height) && point.height > 0) {
                stored.height = point.height;
            }
            placeDialogPoint(targetId, stored);
            return stored;
        },
        clearDialogPoint: removeDialogPoint,
        // A virtual target designates something the native registry cannot
        // know, such as an area of the board scene. The caller computes its
        // CSS box and moves it again whenever the view changes.
        setVirtualTarget: function (targetId, rect) {
            var usable = rect && isFinite(rect.x) && isFinite(rect.y) && rect.width > 0 && rect.height > 0;
            return apply({
                targetId: targetId,
                kind: "virtual",
                available: !!usable,
                visible: !!usable,
                enabled: !!usable,
                reason: usable ? undefined : "unavailable",
                rect: usable ? cssToLogical(rect) : null
            });
        },
        apply: apply,
        applyAll: applyAll,
        logicalToCss: logicalToCss,
        cssToLogical: cssToLogical
    });
})();