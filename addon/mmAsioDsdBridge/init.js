/*
 * Watches the player and tells the output plugin which file is current.
 * trackChanged, play and listReordered are states of the one playbackState
 * event. A repeated play is sent on purpose: the plugin absorbs it, and
 * MediaMonkey does not raise trackChanged when the same track starts again.
 */
(function () {
    'use strict';

    var NOTIFY_STATES = {
        trackChanged: true,
        play: true,
        listReordered: true
    };

    // localRequirejs resolves against whichever script MediaMonkey loaded last.
    // Called from a playback callback, that is some other addon, and the miss
    // raises a dialog before the exception can be caught. Load once, now,
    // while this file is the current script.
    if (!(typeof window !== 'undefined' && window.mmAsioBridge && window.mmAsioBridge.client)) {
        if (typeof localRequirejs === 'function') {
            try {
                localRequirejs('bridgeClient');
            } catch (ignored) { /* bridgeClient.js sits beside init.js */ }
        }
    }

    function client() {
        var bridge = (typeof window !== 'undefined') ? window.mmAsioBridge : null;
        return (bridge && bridge.client) ? bridge.client : null;
    }

    function pathOf(track) {
        try {
            if (track && track.path) {
                return String(track.path);
            }
        } catch (ignored) { /* a track without a readable path is not routable */ }
        return '';
    }

    function notifyCurrent(bridge) {
        var current = '';
        var next = '';
        try {
            current = pathOf(app.player.getCurrentTrack());
        } catch (ignored) { /* player not ready */ }
        try {
            next = pathOf(app.player.getNextTrack());
        } catch (ignored) { /* no next track, including shuffle at the end */ }
        if (!current) {
            return;
        }
        bridge.notifyTrack(current, next).then(function () {
            bridge.log('Info', 'track change notification sent');
        }).then(null, function () {
            bridge.log('Info', 'session reconnect');
        });
    }

    function onPlaybackState(state) {
        try {
            if (!NOTIFY_STATES[state]) {
                return;
            }
            var bridge = client();
            if (!bridge) {
                return;
            }
            notifyCurrent(bridge);
        } catch (ignored) { /* a watcher must not break playback */ }
    }

    function start() {
        var bridge = client();
        if (!bridge) {
            return;
        }
        // Listen before any request. A failed startup fetch must not skip this,
        // or a .dsf Open() never hears the path and plays PCM.
        try {
            app.listen(app.player, 'playbackState', onPlaybackState);
        } catch (ignored) { /* listening failed; the menu still works */ }
        try {
            bridge.log('Info', 'startup session attach');
            notifyCurrent(bridge);
        } catch (ignored) { /* the plugin may not be listening yet */ }
    }

    try {
        if (typeof window !== 'undefined' && typeof window.whenReady === 'function') {
            window.whenReady(start);
        } else {
            start();
        }
    } catch (ignored) { /* startup must not throw into MediaMonkey */ }
})();
