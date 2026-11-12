/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard, licensed under GPLv3 with the OpenSSL
 * linking exception. See the LICENSE file for the full license text.
 */

/*
 * TourGuide.js mechanics for OpenBoard guidance hosts.
 *
 * The adapter is the only place that talks to the bundled TourGuide.js. It
 * resolves semantic native targets, drives the library from a caller-provided
 * step description, measures the visible guide elements and reports the native
 * overlay layout. Pedagogical decisions stay in the calling page.
 *
 * TourGuide.js 0.0.27 hardcodes global element ids (tg-dialog-title, tg-arrow,
 * ...) and keeps exited dialogs in the DOM, so a page may only host one client
 * instance. The adapter therefore owns a single long-lived client and reuses it
 * for every visit.
 */
(function () {
    "use strict";

    var VENDOR_SCRIPT = "vendor/tourguide/tour.js";
    var REGION_SELECTOR = ".tg-dialog, .tg-pointer, [data-guide-region]";
    var LAYOUT_FALLBACK_DELAY = 120;
    var LAYOUT_RETRY_LIMIT = 24;
    var LAYOUT_NOTIFY_DELAY = 150;
    // The dialog slides between steps (300ms transition) and the pointer sticks
    // out of the dialog box: both need a small margin around measured regions.
    var REGION_PADDING = 10;
    // The pointer is a thin decoration drawn right around the guided target.
    // The native mask is also the input region, so a wide padding there would
    // swallow presses meant for the target itself (a highlighter stroke
    // started on the edge of the word, a button border).
    var DECORATION_PADDING = 2;
    // The pointer alone marks the guided target: its tip stops this far short
    // of the raw control/word edge, so it reads as pointing at it rather than
    // overlapping it.
    var POINTER_EDGE_GAP = 6;
    // While the bubble, its pointer or the spotlight move, the page follows
    // them on every frame, but the native mask only changes when the motion
    // needs a wider region: each mask update reshapes the overlay window, and
    // doing it on every frame made the glide stutter. Tracking lasts at least
    // TRACK_MIN_DURATION, stops as soon as everything has landed, and gives up
    // after TRACK_MAX_DURATION. A loop without frame for TRACK_STALL_DELAY
    // (overlay hidden, page throttled) is considered stopped.
    var TRACK_MIN_DURATION = 150;
    var TRACK_MAX_DURATION = 2000;
    var TRACK_STALL_DELAY = 250;
    // Steps flagged `spotlight` dim the whole application except the shown
    // control. The hole keeps this margin around the control so it reads as
    // lit, while still letting presses reach the native control underneath.
    var SPOTLIGHT_PADDING = 6;
    // The vendor arrow is hidden: the adapter draws its own triangle so the tip
    // can reach the exact target point instead of stopping 15px short.
    var POINTER_BASE = 18;
    var POINTER_MIN_LENGTH = 6;
    var POINTER_MAX_LENGTH = 110;
    // Targets below this share of the viewport are treated as native controls.
    var SMALL_TARGET_RATIO = 0.1;

    var integration = null;
    var library = null;
    var subscribed = false;
    var surfaceReady = false;
    var watchPromise = null;

    var tour = { active: false, index: 0, pendingIndex: null, steps: [], handlers: null, visitId: 0, finalized: true, transitioning: false };
    var client = null;
    var startPromise = null;
    var closingPromise = null;

    var layoutRevision = 0;
    var layoutPending = false;
    var pendingEmpty = false;
    var layoutFallback = null;
    // Last mask sent to the native host (CSS pixels) and its identity: the
    // same layout is never sent twice.
    var sentLayout = null;
    var sentLayoutKey = null;
    var tracking = null;
    var trackingToken = 0;

    function loadVendor() {
        if (window.tourguide && window.tourguide.TourGuideClient) {
            return Promise.resolve(window.tourguide);
        }
        return new Promise(function (resolve, reject) {
            var script = document.createElement("script");
            script.src = VENDOR_SCRIPT;
            script.onload = function () {
                if (window.tourguide && window.tourguide.TourGuideClient) {
                    resolve(window.tourguide);
                } else {
                    reject(new Error("The bundled TourGuide.js does not expose TourGuideClient."));
                }
            };
            script.onerror = function () {
                reject(new Error("The bundled TourGuide.js could not be loaded."));
            };
            document.head.appendChild(script);
        });
    }

    function connect() {
        if (integration) {
            return Promise.resolve(integration);
        }
        var bridge = window.__tutorialIntegration;
        if (!bridge || typeof QWebChannel !== "function" || typeof qt === "undefined" || !qt.webChannelTransport) {
            return Promise.reject(new Error("QWebChannel is unavailable in the guidance host."));
        }
        // The host injects a shared channel before page scripts run and already
        // connects the OpenBoard facade on it. Creating a second QWebChannel
        // would replace the transport message handler and lose its responses,
        // so the injected channel is the only one used.
        function connectInjected() {
            if (!window.channel || !window.channel.tutorialBridge) {
                return null;
            }
            return Promise.resolve(bridge.connect(window.channel.tutorialBridge)).then(function (result) {
                integration = bridge;
                return result;
            });
        }
        var pending = connectInjected();
        if (pending) {
            return pending;
        }
        return Promise.resolve(window.openboardReady).catch(function () {
            // The channel objects are published before the facade is connected.
        }).then(function () {
            var injected = connectInjected();
            if (injected) {
                return injected;
            }
            throw new Error("The guidance channel was not injected by the host.");
        });
    }

    function initialize() {
        if (surfaceReady) {
            return Promise.resolve(window.__tutorialTargets.surface);
        }
        return connect().then(function () {
            // Listen before reading the surface: the welcome page must follow
            // window resizes (maximise, screen change) even before any visit.
            subscribe();
            return integration.invoke("getCapabilities", {});
        }).then(function (capabilities) {
            var surface = capabilities.surface
                || (capabilities.surfaces && capabilities.surfaces.length ? capabilities.surfaces[0] : null);
            var surfaceId = capabilities.surfaceId || (surface && surface.surfaceId) || "mainWindow";
            window.__tutorialTargets.setSurface(surface, surfaceId);
            surfaceReady = true;
            return window.__tutorialTargets.surface;
        });
    }

    // Geometry the adapter cannot know about (a scene item located by the
    // presentation) must be measured again after the window or the targets
    // moved: tell the presentation once the burst of changes settled.
    var layoutNotifyTimer = null;
    function notifyLayout() {
        if (layoutNotifyTimer !== null) {
            clearTimeout(layoutNotifyTimer);
        }
        layoutNotifyTimer = setTimeout(function () {
            layoutNotifyTimer = null;
            if (tour.active && tour.handlers && typeof tour.handlers.onLayout === "function") {
                tour.handlers.onLayout(tour.index, tour.steps[tour.index]);
            }
        }, LAYOUT_NOTIFY_DELAY);
    }

    function subscribe() {
        if (subscribed || !integration) {
            return;
        }
        subscribed = true;
        integration.onEvent(function (event) {
            if (!event || typeof event.type !== "string") {
                return;
            }
            if (event.type === "uiTargetsChanged") {
                window.__tutorialTargets.applyAll(event.data && event.data.targets ? event.data.targets : []);
            } else if (event.type === "uiSurfaceChanged") {
                var surface = event.data && (event.data.surface || event.data);
                if (surface) {
                    window.__tutorialTargets.setSurface(surface, surface.surfaceId);
                }
            }
            if (tour.active) {
                repositionDialog();
                notifyLayout();
            } else if (event.type === "uiSurfaceChanged") {
                refresh();
            }
        });
    }

    function watchTargets(targetIds) {
        if (watchPromise) {
            return watchPromise;
        }
        watchPromise = initialize().then(function () {
            return loadVendor();
        }).then(function (loaded) {
            library = loaded;
            return integration.invoke("watchUiTargets", {
                targetIds: targetIds,
                surfaceId: window.__tutorialTargets.surfaceId
            });
        }).then(function (watched) {
            window.__tutorialTargets.setSurface(watched.surface, watched.surfaceId);
            window.__tutorialTargets.setSubscription(watched.subscriptionId);
            window.__tutorialTargets.applyAll(watched.targets || []);
            subscribe();
            return watched;
        });
        watchPromise = watchPromise.catch(function (error) {
            watchPromise = null;
            throw error;
        });
        return watchPromise;
    }

    function currentTargetId() {
        var step = tour.steps[Math.min(tour.index, tour.steps.length - 1)];
        return step && step.targetId ? step.targetId : null;
    }

    // The triangle is drawn as inline SVG rather than a clip-path: a clipped
    // box cannot carry the thin outline shown on board steps.
    var SVG_NS = "http://www.w3.org/2000/svg";

    function ensurePointer() {
        var element = document.querySelector(".tg-pointer");
        if (!element) {
            element = document.createElement("div");
            element.className = "tg-pointer";
            element.setAttribute("aria-hidden", "true");
            var shape = document.createElementNS(SVG_NS, "svg");
            shape.setAttribute("class", "tg-pointer-shape");
            var fill = document.createElementNS(SVG_NS, "polygon");
            fill.setAttribute("class", "tg-pointer-fill");
            var edge = document.createElementNS(SVG_NS, "polyline");
            edge.setAttribute("class", "tg-pointer-edge");
            shape.appendChild(fill);
            shape.appendChild(edge);
            element.appendChild(shape);
            document.body.appendChild(element);
        }
        return element;
    }

    // Points are [x, y] in pixels inside the pointer box, `depth` is the
    // distance from the base to the tip. The outline follows both slanted
    // sides only: it starts in the middle of the bubble's border row, so it
    // continues that border into the tip, and leaves the base open.
    function shapePointer(element, baseA, tip, baseB, depth) {
        var ratio = depth > 0 ? Math.min(0.5 / depth, 1) : 0;
        function toward(point) {
            return [point[0] + (tip[0] - point[0]) * ratio, point[1] + (tip[1] - point[1]) * ratio];
        }
        function points(list) {
            return list.map(function (point) { return point[0] + "," + point[1]; }).join(" ");
        }
        var fill = element.querySelector(".tg-pointer-fill");
        var edge = element.querySelector(".tg-pointer-edge");
        if (fill) {
            fill.setAttribute("points", points([baseA, tip, baseB]));
        }
        if (edge) {
            edge.setAttribute("points", points([toward(baseA), tip, toward(baseB)]));
        }
    }

    // The pointer fades out instead of vanishing instantly, so a step change
    // never reads as an abrupt cut: it's simply not visible while it is
    // mid-flight to its next position, then fades back in once landed.
    function hidePointer() {
        var element = document.querySelector(".tg-pointer");
        if (element) {
            element.style.opacity = "0";
        }
    }

    // The pointer is a triangle whose base sits on the nearest dialog edge and
    // whose tip is placed exactly on the guided target centre, so the bubble
    // really shows where the eye must look.
    function sideForPoint(dialogRect, pointX, pointY) {
        if (pointY >= dialogRect.bottom) {
            return "down";
        }
        if (pointY <= dialogRect.top) {
            return "up";
        }
        if (pointX <= dialogRect.left) {
            return "left";
        }
        if (pointX >= dialogRect.right) {
            return "right";
        }
        var gaps = [
            { side: "up", value: pointY - dialogRect.top },
            { side: "down", value: dialogRect.bottom - pointY },
            { side: "left", value: pointX - dialogRect.left },
            { side: "right", value: dialogRect.right - pointX }
        ];
        gaps.sort(function (a, b) { return a.value - b.value; });
        return gaps[0].side;
    }

    function currentStep() {
        return tour.steps[Math.min(tour.index, tour.steps.length - 1)] || null;
    }

    function ensureSpotlight() {
        var element = document.querySelector(".tg-spotlight");
        if (!element) {
            element = document.createElement("div");
            element.className = "tg-spotlight";
            element.setAttribute("aria-hidden", "true");
            document.body.appendChild(element);
        }
        return element;
    }

    // Leaving the visit: the veil must not keep blocking the application while
    // it fades, so it goes away at once.
    function removeSpotlight() {
        var element = document.querySelector(".tg-spotlight");
        if (element) {
            element.remove();
        }
    }

    function hideSpotlight() {
        var element = document.querySelector(".tg-spotlight");
        if (element) {
            element.style.opacity = "0";
        }
    }

    // The spotlight follows the target on every tracked frame. It first
    // appears in place (no slide from its previous spot), then glides with
    // the same easing as the dialog when the lit control changes.
    // A step flagged `spotlight: "veil"` dims everything with no lit hole:
    // the hole shrinks to nothing in the middle of its target (or of the
    // window), so no press reaches the application.
    function updateSpotlight() {
        var step = currentStep();
        var targetId = step && step.spotlight ? step.targetId : null;
        var target = tour.active && targetId ? window.__tutorialTargets.element(targetId) : null;
        var rect = target ? target.getBoundingClientRect() : null;
        if (tour.active && step && step.spotlight === "veil") {
            var x = rect ? rect.left + rect.width / 2 : window.innerWidth / 2;
            var y = rect ? rect.top + rect.height / 2 : window.innerHeight / 2;
            // Padded below, the hole ends up 0px wide.
            rect = { left: x + SPOTLIGHT_PADDING, top: y + SPOTLIGHT_PADDING,
                width: -2 * SPOTLIGHT_PADDING, height: -2 * SPOTLIGHT_PADDING, veil: true };
        }
        if (!rect || (!rect.veil && (rect.width <= 0 || rect.height <= 0))) {
            hideSpotlight();
            return;
        }
        var element = ensureSpotlight();
        var hidden = parseFloat(getComputedStyle(element).opacity) < 0.01 && element.style.opacity !== "1";
        if (hidden) {
            element.classList.add("tg-spotlight-instant");
        }
        element.style.left = (rect.left - SPOTLIGHT_PADDING) + "px";
        element.style.top = (rect.top - SPOTLIGHT_PADDING) + "px";
        element.style.width = (rect.width + 2 * SPOTLIGHT_PADDING) + "px";
        element.style.height = (rect.height + 2 * SPOTLIGHT_PADDING) + "px";
        if (hidden) {
            void element.offsetWidth;
            element.classList.remove("tg-spotlight-instant");
        }
        element.style.opacity = "1";
    }

    function updatePointer() {
        watchDialog();
        updateSpotlight();
        var targetId = currentTargetId();
        var anchor = targetId ? window.__tutorialTargets.pointElement(targetId) : null;
        var dialog = document.querySelector(".tg-dialog");
        if (!tour.active || tour.transitioning || !anchor || !dialog || dialog.style.display === "none") {
            hidePointer();
            return;
        }
        var dialogRect = dialog.getBoundingClientRect();
        var pointRect = anchor.getBoundingClientRect();
        if (!dialogRect.width || !dialogRect.height) {
            hidePointer();
            return;
        }
        var pointX = pointRect.left + pointRect.width / 2;
        var pointY = pointRect.top + pointRect.height / 2;
        var side = sideForPoint(dialogRect, pointX, pointY);
        // On a native control the tip touches the edge facing the bubble, the
        // way a speech bubble designates a button, instead of hiding its icon.
        var box = window.__tutorialTargets.element(targetId);
        box = box ? box.getBoundingClientRect() : null;
        if (targetId.indexOf("tool.") === 0 && (side === "left" || side === "right" ||
            pointX < dialogRect.left + 6 || pointX > dialogRect.right - 6)) {
            hidePointer();
            return;
        }
        if (!window.__tutorialTargets.pointOverride(targetId) && isSmallTarget(box)) {
            // Stop a small gap outside the control instead of on top of it.
            if (side === "down" && box.top - POINTER_EDGE_GAP > dialogRect.bottom) {
                pointY = box.top - POINTER_EDGE_GAP;
            } else if (side === "up" && box.bottom + POINTER_EDGE_GAP < dialogRect.top) {
                pointY = box.bottom + POINTER_EDGE_GAP;
            } else if (side === "right" && box.left - POINTER_EDGE_GAP > dialogRect.right) {
                pointX = box.left - POINTER_EDGE_GAP;
            } else if (side === "left" && box.right + POINTER_EDGE_GAP < dialogRect.left) {
                pointX = box.right + POINTER_EDGE_GAP;
            }
        } else if (box && box.width > 0) {
            // A caller-provided point on the top or bottom edge of the box
            // (for example a scene item) also stops just outside it.
            if (side === "down" && Math.abs(pointY - box.top) <= 1) {
                pointY = box.top - POINTER_EDGE_GAP;
            } else if (side === "up" && Math.abs(pointY - box.bottom) <= 1) {
                pointY = box.bottom + POINTER_EDGE_GAP;
            }
        }
        var gap = side === "up" ? dialogRect.top - pointY
            : side === "down" ? pointY - dialogRect.bottom
                : side === "left" ? dialogRect.left - pointX
                    : pointX - dialogRect.right;
        if (gap < POINTER_MIN_LENGTH) {
            hidePointer();
            return;
        }
        var length = Math.min(gap, POINTER_MAX_LENGTH);
        var base = Math.min(POINTER_BASE, Math.max(10, length + 4));
        // The box overlaps the bubble's 1px border so the tail grows out of
        // it; the tip lands exactly on the point.
        var depth = length + 1;
        var element = ensurePointer();
        // On the board the tail gets a thin outline continuing the bubble's
        // border; on a tool (dimmed surroundings) it stays plain.
        element.classList.toggle("tg-pointer-outlined", targetId.indexOf("tool.") !== 0);
        element.style.opacity = "1";
        if (side === "up" || side === "down") {
            var baseLeft = Math.min(Math.max(pointX - base / 2, dialogRect.left + 6), dialogRect.right - base - 6);
            var tipX = pointX - baseLeft;
            element.style.left = baseLeft + "px";
            element.style.top = (side === "down" ? dialogRect.bottom - 1 : dialogRect.top - length) + "px";
            element.style.width = base + "px";
            element.style.height = depth + "px";
            if (side === "down") {
                shapePointer(element, [0, 0], [tipX, depth], [base, 0], depth);
            } else {
                shapePointer(element, [0, depth], [tipX, 0], [base, depth], depth);
            }
        } else {
            var baseTop = Math.min(Math.max(pointY - base / 2, dialogRect.top + 6), dialogRect.bottom - base - 6);
            var tipY = pointY - baseTop;
            element.style.left = (side === "right" ? dialogRect.right - 1 : dialogRect.left - length) + "px";
            element.style.top = baseTop + "px";
            element.style.width = depth + "px";
            element.style.height = base + "px";
            if (side === "right") {
                shapePointer(element, [0, 0], [depth, tipY], [0, base], depth);
            } else {
                shapePointer(element, [depth, 0], [0, tipY], [depth, base], depth);
            }
        }
    }

    // `dialogMargin` widens the bubble's region only: while it moves, the mask
    // also covers the room its pointer may take around it.
    function visibleRegionCss(dialogMargin) {
        var rects = [];
        document.querySelectorAll(REGION_SELECTOR).forEach(function (element) {
            var rect = element.getBoundingClientRect();
            if (rect.width <= 0 || rect.height <= 0) {
                return;
            }
            var isPointer = element.classList.contains("tg-pointer");
            // A faded-out pointer keeps its box: it must not swallow presses.
            // Once the visit is over it is gone for good, even mid-fade.
            if (isPointer && (!tour.active || (element.style.opacity === "0"
                && parseFloat(getComputedStyle(element).opacity) < 0.01))) {
                return;
            }
            var padding = isPointer ? DECORATION_PADDING : REGION_PADDING;
            // The native mask is delivered asynchronously. While the bubble
            // slides, cover its remaining path as well as its current frame so
            // it cannot be cut off by a layout update arriving one frame late.
            // The left/top transition is permanent (see tutorial.css), so the
            // inline position is always the destination.
            if (element.classList.contains("tg-dialog")) {
                padding += dialogMargin || 0;
                var finalX = parseFloat(element.style.left);
                var finalY = parseFloat(element.style.top);
                if (isFinite(finalX) && isFinite(finalY)) {
                    var right = Math.max(rect.right, finalX + element.offsetWidth);
                    var bottom = Math.max(rect.bottom, finalY + element.offsetHeight);
                    rect = { left: Math.min(rect.left, finalX), top: Math.min(rect.top, finalY),
                        width: right - Math.min(rect.left, finalX), height: bottom - Math.min(rect.top, finalY) };
                }
            }
            rects.push({
                x: rect.left - padding,
                y: rect.top - padding,
                width: rect.width + 2 * padding,
                height: rect.height + 2 * padding
            });
        });
        return rects.concat(spotlightBands());
    }

    // While the dim veil is painted, the overlay must be visible everywhere
    // except the lit hole: four bands around it. The hole stays outside the
    // mask, so the highlighted native control still receives presses.
    function spotlightBands() {
        var element = document.querySelector(".tg-spotlight");
        if (!element || parseFloat(getComputedStyle(element).opacity) < 0.01) {
            return [];
        }
        var width = window.innerWidth;
        var height = window.innerHeight;
        var hole = element.getBoundingClientRect();
        var left = Math.max(0, Math.min(width, hole.left));
        var right = Math.max(left, Math.min(width, hole.right));
        var top = Math.max(0, Math.min(height, hole.top));
        var bottom = Math.max(top, Math.min(height, hole.bottom));
        return [
            { x: 0, y: 0, width: width, height: top },
            { x: 0, y: bottom, width: width, height: height - bottom },
            { x: 0, y: top, width: left, height: bottom - top },
            { x: right, y: top, width: width - right, height: bottom - top }
        ].filter(function (band) { return band.width > 0 && band.height > 0; });
    }

    function nearlyEqual(a, b, tolerance) {
        return Math.abs(a - b) <= (tolerance === undefined ? 0.5 : tolerance);
    }

    // The bubble has landed once its painted position matches its inline
    // destination (the left/top transition is permanent).
    function dialogSettled() {
        var dialog = document.querySelector(".tg-dialog");
        if (!dialog || dialog.style.display === "none") {
            return true;
        }
        var rect = dialog.getBoundingClientRect();
        var left = parseFloat(dialog.style.left);
        var top = parseFloat(dialog.style.top);
        if (rect.width <= 0 || rect.height <= 0 || !isFinite(left) || !isFinite(top)) {
            return true;
        }
        return nearlyEqual(rect.left, left) && nearlyEqual(rect.top, top);
    }

    function spotlightSettled() {
        var element = document.querySelector(".tg-spotlight");
        if (!element) {
            return true;
        }
        var target = element.style.opacity === "1" ? 1 : 0;
        if (!nearlyEqual(parseFloat(getComputedStyle(element).opacity), target, 0.01)) {
            return false;
        }
        if (target === 0) {
            return true;
        }
        var rect = element.getBoundingClientRect();
        return nearlyEqual(rect.left, parseFloat(element.style.left))
            && nearlyEqual(rect.top, parseFloat(element.style.top))
            && nearlyEqual(rect.width, parseFloat(element.style.width))
            && nearlyEqual(rect.height, parseFloat(element.style.height));
    }

    function layoutSettled() {
        return !tour.transitioning && dialogSettled() && spotlightSettled();
    }

    function stepHasSpotlight(index) {
        var step = index === null || index === undefined ? null : tour.steps[index];
        return !!(step && step.spotlight);
    }

    // During a step change the veil may appear, move or fade: its bands then
    // change on every frame. At the start of a visit it is about to fade in.
    function spotlightInMotion() {
        var element = document.querySelector(".tg-spotlight");
        var shown = !!element && parseFloat(getComputedStyle(element).opacity) >= 0.01;
        if (tour.transitioning) {
            return shown || stepHasSpotlight(tour.pendingIndex) || stepHasSpotlight(tour.index);
        }
        return (tour.active && stepHasSpotlight(tour.index) && !shown) || !spotlightSettled();
    }

    // Region covering everything that may be painted until the motion ends.
    // The page is transparent outside the bubble and the veil, so a wider
    // mask costs nothing visually: it only catches presses for a moment.
    function motionRegionsCss() {
        if (tour.active && spotlightInMotion()) {
            return [{ x: 0, y: 0, width: window.innerWidth, height: window.innerHeight }];
        }
        return visibleRegionCss(POINTER_MAX_LENGTH);
    }

    function roundRegion(region) {
        var left = Math.floor(region.x);
        var top = Math.floor(region.y);
        return {
            x: left,
            y: top,
            width: Math.ceil(region.x + region.width) - left,
            height: Math.ceil(region.y + region.height) - top
        };
    }

    function sendLayout(regionsCss) {
        if (!integration) {
            return;
        }
        var width = window.innerWidth;
        var height = window.innerHeight;
        var regions = regionsCss.map(roundRegion).filter(function (region) {
            return region.width > 0 && region.height > 0;
        });
        var logical = regions.map(window.__tutorialTargets.cssToLogical);
        var surfaceId = window.__tutorialTargets.surfaceId;
        var key = JSON.stringify([surfaceId, width, height, logical]);
        if (key === sentLayoutKey) {
            return;
        }
        sentLayoutKey = key;
        sentLayout = { regions: regions, width: width, height: height };
        layoutRevision += 1;
        integration.invoke("setOverlayLayout", {
            presentationRevision: layoutRevision,
            surfaceId: surfaceId,
            geometryRevision: 0,
            cssViewport: { width: width, height: height },
            visibleRegions: logical,
            interactiveRegions: logical
        }).catch(function (error) {
            // A rejected layout was not applied: send it again next time.
            if (sentLayoutKey === key) {
                sentLayoutKey = null;
                sentLayout = null;
            }
            if (error && error.code === "CANCELLED") {
                return;
            }
            console.warn("OpenBoard guide layout rejected", error);
        });
    }

    // Parts of `part` outside `cut` (at most four rects). Slivers thinner than
    // half a pixel are rounding noise and dropped.
    function subtractRect(part, cut) {
        var left = Math.max(part.x, cut.x);
        var top = Math.max(part.y, cut.y);
        var right = Math.min(part.x + part.width, cut.x + cut.width);
        var bottom = Math.min(part.y + part.height, cut.y + cut.height);
        if (right <= left || bottom <= top) {
            return [part];
        }
        var partRight = part.x + part.width;
        var partBottom = part.y + part.height;
        return [
            { x: part.x, y: part.y, width: part.width, height: top - part.y },
            { x: part.x, y: bottom, width: part.width, height: partBottom - bottom },
            { x: part.x, y: top, width: left - part.x, height: bottom - top },
            { x: right, y: top, width: partRight - right, height: bottom - top }
        ].filter(function (piece) { return piece.width > 0.5 && piece.height > 0.5; });
    }

    // With the veil, the mask is made of bands: a region is covered when the
    // union of the sent rects contains it, not necessarily a single rect.
    function layoutCovers(regionsCss) {
        if (!sentLayout || sentLayout.width !== window.innerWidth || sentLayout.height !== window.innerHeight) {
            return false;
        }
        return regionsCss.every(function (region) {
            var remaining = region.width > 0 && region.height > 0 ? [region] : [];
            sentLayout.regions.forEach(function (sent) {
                var pieces = [];
                remaining.forEach(function (part) {
                    pieces = pieces.concat(subtractRect(part, sent));
                });
                remaining = pieces;
            });
            return remaining.length === 0;
        });
    }

    // Widen the native mask only when what is (or is about to be) painted
    // leaves the current one: a step change sends a single envelope up front.
    function ensureMotionLayout(anticipate) {
        var needed = anticipate ? motionRegionsCss() : visibleRegionCss(0);
        if (!layoutCovers(needed)) {
            sendLayout(motionRegionsCss());
        }
    }

    function sendPreciseLayout() {
        sendLayout(visibleRegionCss(0));
    }

    function trackingActive() {
        return !!tracking && performance.now() - tracking.lastFrame <= TRACK_STALL_DELAY;
    }

    function scheduleTrack(token) {
        var next = function () { trackFrame(token); };
        // Hidden pages get no animation frame: keep a slow timer so the
        // precise mask is still sent once everything has landed.
        if (document.visibilityState === "hidden") {
            setTimeout(next, 100);
        } else {
            requestAnimationFrame(next);
        }
    }

    function trackFrame(token) {
        if (!tracking || tracking.token !== token || !integration) {
            return;
        }
        var now = performance.now();
        tracking.lastFrame = now;
        // The pointer tip and the spotlight follow the bubble on every frame.
        updatePointer();
        if (now >= tracking.maxEnd || (now >= tracking.minEnd && layoutSettled())) {
            tracking = null;
            sendPreciseLayout();
            return;
        }
        ensureMotionLayout(false);
        scheduleTrack(token);
    }

    // Follow the bubble, its pointer and the spotlight until they have landed,
    // then send the precise mask once. `anticipate` sends the motion envelope
    // right away, before anything starts to move (step changes).
    // `minDuration` is the shortest follow-up (TRACK_MIN_DURATION by default).
    function trackLayout(anticipate, minDuration) {
        if (!integration) {
            return;
        }
        var now = performance.now();
        if (tracking && !trackingActive()) {
            tracking = null;
        }
        if (!tracking) {
            trackingToken += 1;
            tracking = { token: trackingToken, minEnd: 0, maxEnd: 0, lastFrame: now };
            scheduleTrack(trackingToken);
        }
        tracking.minEnd = Math.max(tracking.minEnd,
            now + (minDuration === undefined ? TRACK_MIN_DURATION : minDuration));
        tracking.maxEnd = Math.max(tracking.maxEnd, now + TRACK_MAX_DURATION);
        if (anticipate) {
            ensureMotionLayout(true);
        }
    }

    function flushLayout() {
        if (!layoutPending) {
            return;
        }
        layoutPending = false;
        if (layoutFallback !== null) {
            clearTimeout(layoutFallback);
            layoutFallback = null;
        }
        if (pendingEmpty) {
            tracking = null;
            sendLayout([]);
            return;
        }
        // A running tracking loop sends the precise mask when it stops.
        if (trackingActive()) {
            return;
        }
        if (!layoutSettled()) {
            trackLayout(false);
            return;
        }
        sendPreciseLayout();
    }

    function pushLayout(empty) {
        if (!integration) {
            return;
        }
        if (layoutPending) {
            pendingEmpty = !!empty;
            return;
        }
        layoutPending = true;
        pendingEmpty = !!empty;
        // requestAnimationFrame coalesces layout updates; the timer keeps the
        // native host responsive when frame callbacks are throttled.
        requestAnimationFrame(flushLayout);
        layoutFallback = setTimeout(flushLayout, LAYOUT_FALLBACK_DELAY);
    }

    function refresh() {
        pushLayout(false);
    }

    // The vendor updates the dialog asynchronously after start() (dialog node
    // creation, positions, fonts). Keep pushing the layout while the dialog has
    // no measurable rect so the native mask always mirrors what is on screen.
    function ensureLayout() {
        var attempts = 0;
        function tick() {
            if (!tour.active) {
                return;
            }
            var dialog = document.querySelector(".tg-dialog");
            var rect = dialog ? dialog.getBoundingClientRect() : null;
            pushLayout(false);
            if (rect && rect.width > 0 && rect.height > 0) {
                return;
            }
            attempts += 1;
            if (attempts >= LAYOUT_RETRY_LIMIT) {
                return;
            }
            requestAnimationFrame(tick);
        }
        requestAnimationFrame(tick);
    }

    function cleanupStrayGuideNodes() {
        document.querySelectorAll(".tg-dialog, .tg-backdrop").forEach(function (node) {
            if (client && (node === client.dialog || node === client.backdrop)) {
                return;
            }
            node.remove();
        });
    }

    // A native control is small. A wide reference band centred on its button
    // leaves no lateral space for floating-ui's automatic placement, so the
    // bubble can only sit above or below the stylus palette.
    function isSmallTarget(box) {
        return box && box.width > 0 && box.height > 0 &&
            box.width * box.height < SMALL_TARGET_RATIO * window.innerWidth * window.innerHeight;
    }

    function dialogReference(targetId) {
        if (!targetId) {
            return null;
        }
        var provided = window.__tutorialTargets.dialogElement
            ? window.__tutorialTargets.dialogElement(targetId) : null;
        if (provided) {
            return provided;
        }
        var anchor = window.__tutorialTargets.element(targetId);
        var anchorBox = anchor ? anchor.getBoundingClientRect() : null;
        if (!anchorBox || anchorBox.width <= 0 || anchorBox.height <= 0) {
            return null;
        }
        if (isSmallTarget(anchorBox)) {
            if (targetId.indexOf("tool.") === 0) {
                var band = document.querySelector('[data-dialog-band="' + targetId + '"]');
                if (!band) {
                    band = document.createElement("div");
                    band.className = "tg-anchor";
                    band.setAttribute("data-dialog-band", targetId);
                    band.setAttribute("aria-hidden", "true");
                    document.getElementById("tutorial-anchors").appendChild(band);
                }
                var box = anchor.getBoundingClientRect();
                var span = 2 * window.innerWidth;
                band.style.left = (box.left + box.width / 2 - span) + "px";
                band.style.top = box.top + "px";
                band.style.width = (2 * span) + "px";
                band.style.height = box.height + "px";
                return band;
            }
            return anchor;
        }
        // A large panel the learner works in (a palette) must stay
        // uncovered: the bubble goes beside its whole box. Only the board
        // itself is designated by its centre point.
        return targetId === "board.viewport" ? null : anchor;
    }

    function buildSteps(steps) {
        return steps.map(function (step) {
            var built = {};
            Object.keys(step).forEach(function (key) {
                built[key] = step[key];
            });
            // Dialog placement uses the centre point of the native target:
            // large targets (the board viewport) would otherwise push the
            // dialog outside the screen. The pointer still targets the whole
            // target rectangle through the regular anchor.
            var anchor = null;
            if (step.targetId) {
                anchor = window.__tutorialTargets.pointElement(step.targetId)
                    || document.querySelector(".tg-anchor[data-target-id=\"" + step.targetId + "\"]");
            }
            if (anchor) {
                built.target = anchor;
            }
            var dialogAnchor = dialogReference(step.targetId);
            if (dialogAnchor) {
                built.dialogTarget = dialogAnchor;
            }
            return built;
        });
    }

    // The presentation may move the dialog reference after the step was built
    // (for example once a scene item reported by the API really exists). The
    // vendor reads tourSteps[activeStep].dialogTarget on every update, so the
    // reference can be refreshed right before a reposition.
    function syncDialogTarget(index) {
        if (!client || !client.tourSteps) {
            return;
        }
        var step = client.tourSteps[index === undefined ? client.activeStep : index];
        if (!step || !step.targetId) {
            return;
        }
        step.dialogTarget = dialogReference(step.targetId) || undefined;
    }

    // Native target events arrive in bursts (a tool change moves the palette,
    // updates the stroke settings, ...). Coalesce them into one position update
    // per frame: each vendor update restarts its own animation bookkeeping, and
    // stacked restarts made the bubble stutter.
    var repositionQueued = false;
    function repositionDialog() {
        if (repositionQueued) {
            return;
        }
        repositionQueued = true;
        requestAnimationFrame(function () {
            repositionQueued = false;
            applyReposition();
        });
    }

    function applyReposition() {
        if (!tour.active || !client || typeof client.updatePositions !== "function") {
            return;
        }
        syncDialogTarget();
        var done = Promise.resolve(client.updatePositions());
        // The vendor promise only settles once its 300 ms animation budget is
        // spent: follow the glide from its first frame. The new inline
        // position widens the native mask as soon as it is set (see
        // onDialogStyleChange); bursts that move nothing send nothing.
        trackLayout(false);
        done.then(function () {
            if (!tour.active) {
                return;
            }
            updatePointer();
            refresh();
        }, function () {});
    }

    // When the bubble's content changes inside a step (status line, button
    // state), the vendor keeps the old top/left and the next position update
    // glides it back into place: the bubble first overlaps its target, then
    // slides away. Re-anchor it immediately instead, so it simply grows or
    // shrinks away from what it points at.
    var dialogResizeObserver = null;
    var dialogStyleObserver = null;
    var observedDialog = null;
    var observedDialogSize = null;

    function watchDialog() {
        var dialog = document.querySelector(".tg-dialog");
        if (!dialog || dialog === observedDialog) {
            return;
        }
        if (dialogResizeObserver && observedDialog) {
            dialogResizeObserver.unobserve(observedDialog);
        }
        if (dialogStyleObserver) {
            dialogStyleObserver.disconnect();
        }
        observedDialog = dialog;
        observedDialogSize = null;
        if (typeof ResizeObserver === "function") {
            if (!dialogResizeObserver) {
                dialogResizeObserver = new ResizeObserver(onDialogResize);
            }
            dialogResizeObserver.observe(dialog);
        }
        if (typeof MutationObserver === "function") {
            if (!dialogStyleObserver) {
                dialogStyleObserver = new MutationObserver(onDialogStyleChange);
            }
            dialogStyleObserver.observe(dialog, { attributes: true, attributeFilter: ["style"] });
        }
    }

    // A new inline position starts a glide (the left/top transition is
    // permanent): widen the native mask before the bubble moves rather than
    // one frame late, then follow it until it lands.
    function onDialogStyleChange() {
        var dialog = observedDialog;
        if (!tour.active || !integration || !dialog || dialog.style.display === "none"
                || dialogSettled()) {
            return;
        }
        trackLayout(false);
        ensureMotionLayout(false);
    }

    function onDialogResize() {
        var dialog = observedDialog;
        if (!dialog) {
            return;
        }
        var size = dialog.offsetWidth + "x" + dialog.offsetHeight;
        var changed = observedDialogSize !== null && size !== observedDialogSize;
        observedDialogSize = size;
        if (!changed || !tour.active || tour.transitioning || !client || !client.isVisible
                || dialog.offsetWidth === 0 || typeof client.updatePositions !== "function") {
            return;
        }
        dialog.classList.add("tg-dialog-instant");
        syncDialogTarget();
        Promise.resolve(client.updatePositions()).catch(function () {});
        trackLayout(false);
        // The new top/left lands within this rendering step (microtasks only):
        // commit it without transition, then give the glide back.
        requestAnimationFrame(function () {
            void getComputedStyle(dialog).left;
            dialog.classList.remove("tg-dialog-instant");
        });
    }

    function finalizeVisit() {
        if (tour.finalized) {
            return;
        }
        tour.finalized = true;
        tour.active = false;
        tour.transitioning = false;
        tour.index = 0;
        tour.pendingIndex = null;
        var handlers = tour.handlers;
        tour.handlers = null;
        hidePointer();
        removeSpotlight();
        pushLayout(false);
        if (handlers && typeof handlers.onExit === "function") {
            try {
                handlers.onExit();
            } catch (error) {
                console.warn("OpenBoard guide exit handler failed", error);
            }
        }
    }

    function ensureClient() {
        if (client) {
            return client;
        }
        var instance = new library.TourGuideClient({
            dialogMaxWidth: 360,
            backdropAnimate: false,
            dialogAnimate: true,
            autoScroll: false,
            completeOnFinish: false,
            rememberStep: false,
            keyboardControls: false,
            exitOnClickOutside: false,
            exitOnEscape: false,
            showButtons: false,
            closeButton: false,
            showStepDots: false,
            showStepProgress: false,
            debug: false
        });
        // onAfterStepChange receives (previousIndex, nextIndex) and is not
        // called for the initial step: startVisit reports it explicitly.
        instance.onAfterStepChange(function (previousIndex, stepIndex) {
            if (!tour.active) {
                return;
            }
            var index = typeof stepIndex === "number" ? stepIndex : instance.activeStep;
            if (typeof index === "number" && index >= 0 && index < tour.steps.length) {
                tour.index = index;
            }
            tour.transitioning = false;
            tour.pendingIndex = null;
            updatePointer();
            // Keep following until the bubble and the veil have landed, then
            // send the precise mask once.
            trackLayout(false, 0);
            if (tour.handlers && typeof tour.handlers.onStep === "function") {
                tour.handlers.onStep(tour.index, tour.steps[tour.index]);
            }
        });
        // The position update starts before the library resolves the step
        // change: track the dialog while it travels to its new target. The
        // motion envelope is sent before anything moves, so the native mask
        // does not have to change again until everything has landed.
        instance.onBeforeStepChange(function (previousIndex, nextIndex) {
            if (!tour.active) {
                return;
            }
            tour.transitioning = true;
            tour.pendingIndex = nextIndex;
            hidePointer();
            trackLayout(true);
            var prepare = tour.handlers && tour.handlers.onBeforeStep;
            return Promise.resolve(prepare ? prepare(nextIndex, tour.steps[nextIndex]) : null).then(function () {
                tour.index = nextIndex;
                syncDialogTarget(nextIndex);
                trackLayout(true);
            });
        });
        // The finish flow is completed by onAfterExit: calling exit() from the
        // finish callback would reject the exit the library starts right after.
        instance.onFinish(function () {});
        // The vendor reports the exit from a timer: by then a following visit
        // (a prompt replaced by the lesson) may already run, and must not be
        // finalized in place of the one that left.
        var exitingVisit = null;
        instance.onBeforeExit(function () {
            exitingVisit = tour.visitId;
            hidePointer();
        });
        instance.onAfterExit(function () {
            var visit = exitingVisit;
            exitingVisit = null;
            if (visit === null || visit === tour.visitId) {
                finalizeVisit();
            }
        });
        client = instance;
        return client;
    }

    function startVisit(stepList, handlers, startIndex) {
        if (client && client.isVisible) {
            return closeTour().then(function () {
                return startVisit(stepList, handlers, startIndex);
            });
        }
        var first = Math.max(0, Math.min(stepList.length - 1, startIndex || 0));
        tour.steps = stepList;
        tour.handlers = handlers || null;
        tour.index = first;
        tour.visitId += 1;
        tour.finalized = false;
        tour.active = true;
        cleanupStrayGuideNodes();
        var instance = ensureClient();
        instance.options.steps = buildSteps(stepList);
        // The vendor starts on its activeStep: a resumed visit opens directly
        // on the requested step instead of replaying the previous ones.
        instance.activeStep = first;
        var prepare = tour.handlers && tour.handlers.onBeforeStep;
        var starting = Promise.resolve(prepare ? prepare(first, stepList[first]) : null).then(function () {
            syncDialogTarget(first);
            // The dialog appears and is positioned before start() resolves:
            // open the motion envelope now, the precise mask follows once
            // the bubble and the veil are in place.
            trackLayout(true);
            return instance.start();
        }).then(function () {
            if (!tour.active) {
                return;
            }
            updatePointer();
            pushLayout(false);
            ensureLayout();
            if (tour.handlers && typeof tour.handlers.onStep === "function") {
                tour.handlers.onStep(tour.index, tour.steps[tour.index]);
            }
        }).catch(function (error) {
            console.warn("OpenBoard guide start failed", error);
            finalizeVisit();
            throw error;
        });
        startPromise = starting.then(function () {
            startPromise = null;
        }, function (error) {
            startPromise = null;
            throw error;
        });
        return startPromise;
    }

    function showTour(steps, handlers, startIndex) {
        if (!library) {
            return Promise.reject(new Error("The guide library is not ready."));
        }
        var previous = startPromise || closingPromise || Promise.resolve();
        return previous.catch(function () {
            // A failed previous visit must not block the next one.
        }).then(function () {
            return startVisit(steps, handlers, startIndex);
        });
    }

    // Within a step, the designated element may change (a palette opened by
    // the learner replaces the button that opens it). The bubble, its
    // pointer and the veil follow the new target.
    function retarget(targetId) {
        var step = tour.steps[tour.index];
        if (!tour.active || !client || !step || step.targetId === targetId) {
            return;
        }
        step.targetId = targetId;
        var built = client.tourSteps ? client.tourSteps[client.activeStep] : null;
        if (built) {
            built.targetId = targetId;
            var anchor = targetId ? (window.__tutorialTargets.pointElement(targetId)
                || window.__tutorialTargets.element(targetId)) : null;
            built.target = anchor || document.body;
        }
        hidePointer();
        trackLayout(true);
        repositionDialog();
    }

    function closeTour() {
        if (closingPromise) {
            return closingPromise;
        }
        if (!tour.active && !(client && client.isVisible)) {
            finalizeVisit();
            return Promise.resolve();
        }
        tour.active = false;
        tour.pendingIndex = null;
        hidePointer();
        removeSpotlight();
        var instance = client;
        if (!instance || !instance.isVisible) {
            finalizeVisit();
            return Promise.resolve();
        }
        closingPromise = Promise.resolve(instance.exit()).catch(function (error) {
            console.warn("OpenBoard guide exit failed", error);
        }).then(function () {
            closingPromise = null;
            finalizeVisit();
        });
        return closingPromise;
    }

    function next() {
        if (client && client.isVisible) {
            client.nextStep();
        }
    }

    function prev() {
        if (client && client.isVisible) {
            client.prevStep();
        }
    }

    // Jumps to any step of the running visit (progress dots).
    function goTo(index) {
        if (!client || !client.isVisible || tour.transitioning || index === tour.index ||
                index < 0 || index >= tour.steps.length) {
            return;
        }
        Promise.resolve(client.visitStep(index)).catch(function (error) {
            console.warn("OpenBoard guide could not change step", error);
        });
    }

    function requestClose() {
        if (!integration) {
            return Promise.reject(new Error("The native guidance transport is unavailable."));
        }
        return integration.invoke("closeOverlay", {});
    }

    document.addEventListener("click", function (event) {
        var button = event.target && event.target.closest ? event.target.closest("[data-tg-action]") : null;
        if (!button || button.disabled || !client || !client.isVisible || tour.transitioning) {
            return;
        }
        var action = button.getAttribute("data-tg-action");
        if (action === "next") {
            client.nextStep();
        } else if (action === "prev") {
            client.prevStep();
        } else if (action === "close") {
            closeTour();
        }
    });

    // A CSS transition may outlast the frame tracking window: measure the
    // regions again once the dialog, the veil or the pointer really landed,
    // otherwise the native mask keeps an intermediate shape.
    document.addEventListener("transitionend", function (event) {
        var element = event.target;
        if (!tour.active || !element || !element.classList) {
            return;
        }
        if (element.classList.contains("tg-dialog")) {
            updatePointer();
            refresh();
        } else if (element.classList.contains("tg-spotlight") || element.classList.contains("tg-pointer")) {
            refresh();
        }
    });

    window.addEventListener("resize", function () {
        if (!tour.active || !client) {
            // The welcome card and the status bar are regions too.
            refresh();
            return;
        }
        updatePointer();
        refresh();
        if (typeof client.updatePositions === "function") {
            client.updatePositions();
        }
        notifyLayout();
    });

    window.__tutorialGuide = Object.freeze({
        initialize: initialize,
        watch: watchTargets,
        showTour: showTour,
        retarget: retarget,
        close: closeTour,
        next: next,
        prev: prev,
        goTo: goTo,
        refresh: refresh,
        // Re-anchors the dialog and the pointer after the caller moved the
        // target point (for example onto a scene object found through the API).
        reposition: repositionDialog,
        release: function () {
            pushLayout(true);
        },
        requestClose: requestClose,
        get state() {
            return {
                active: tour.active,
                index: tour.index,
                targetId: currentTargetId(),
                layoutRevision: layoutRevision,
                visible: !!(client && client.isVisible),
                visitId: tour.visitId
            };
        }
    });
})();
