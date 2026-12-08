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

    function loadClient() {
        if (typeof localRequirejs === 'function') {
            try {
                localRequirejs('bridgeClient');
            } catch (ignored) { /* already loaded, or the file is beside init.js */ }
        }
    }

    function client() {
        loadClient();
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
        bridge.log('Info', 'startup session attach');
        try {
            app.listen(app.player, 'playbackState', onPlaybackState);
        } catch (ignored) { /* listening failed; the menu still works */ }
        notifyCurrent(bridge);
    }

    loadClient();
    try {
        if (typeof window !== 'undefined' && typeof window.whenReady === 'function') {
            window.whenReady(start);
        } else {
            start();
        }
    } catch (ignored) { /* startup must not throw into MediaMonkey */ }
})();
