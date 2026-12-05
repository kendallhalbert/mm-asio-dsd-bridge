/*
 * mmProbe: records what MediaMonkey tells an addon about playback, and when.
 *
 * One line per player event is appended to probe_addon.log in the MediaMonkey
 * data folder:
 *
 *   2026-12-05T18:04:11.482Z [addon] state=trackChanged current="D:\a.dsf" next="D:\b.flac" position_ms=0 playing=true paused=false
 *
 * The timestamp has the same form as the lines out_mm_probe.dll writes, so
 * merge_probe_logs.ps1 can interleave the two files.
 *
 * Everything is wrapped in try/catch: a diagnostic must never break the player.
 */
(function () {
    'use strict';

    var LOG_FILE_NAME = 'probe_addon.log';

    var logPath = '';
    var waiting = [];                    // lines produced before the log path is known
    var writeChain = Promise.resolve();  // keeps appends in order

    function stamp() {
        return new Date().toISOString();
    }

    // One event is one line, and a quote never ends a quoted field early.
    function oneLine(value) {
        var text = (value === undefined || value === null) ? '' : String(value);
        return text.replace(/[\u0000-\u001f\u007f"]/g, ' ');
    }

    function report(problem) {
        try {
            console.error('[mmProbe] ' + problem);
        } catch (ignored) { /* no console */ }
    }

    function write(line) {
        writeChain = writeChain.then(function () {
            return app.filesystem.saveTextToFileAsync(logPath, line + '\r\n', { append: true });
        }).then(null, function (error) {
            report('could not append to ' + logPath + ': ' + error);
        });
    }

    function log(text) {
        var line = stamp() + ' [addon] ' + text;
        try {
            console.log('[mmProbe] ' + line);
        } catch (ignored) { /* no console */ }
        if (logPath) {
            write(line);
        } else {
            waiting.push(line);
        }
    }

    function trackPath(track) {
        try {
            return (track && track.path) ? oneLine(track.path) : '';
        } catch (error) {
            return '<error ' + oneLine(error) + '>';
        }
    }

    function read(getter) {
        try {
            var value = getter();
            return (value === undefined || value === null) ? '' : oneLine(value);
        } catch (error) {
            return '<error ' + oneLine(error) + '>';
        }
    }

    function snapshot() {
        var player = app.player;
        return 'current="' + read(function () { return trackPath(player.getCurrentTrack()); }) + '"' +
            ' next="' + read(function () { return trackPath(player.getNextTrack()); }) + '"' +
            ' position_ms=' + read(function () { return player.trackPositionMS; }) +
            ' playing=' + read(function () { return player.isPlaying; }) +
            ' paused=' + read(function () { return player.paused; });
    }

    function listen(eventName, describe) {
        try {
            app.listen(app.player, eventName, function (argument) {
                try {
                    log(describe(argument) + ' ' + snapshot());
                } catch (error) {
                    report(eventName + ' handler failed: ' + error);
                }
            });
            log('listening event=' + eventName);
        } catch (error) {
            log('cannot listen event=' + eventName + ' error="' + oneLine(error) + '"');
        }
    }

    function toast(text) {
        try {
            uitools.toastMessage.show(text, { disableUndo: true });
        } catch (error) {
            report('toast failed: ' + error);
        }
    }

    function resolveLogPath() {
        return Promise.resolve().then(function () {
            return app.filesystem.getDataFolder();
        }).then(function (folder) {
            var text = (folder === undefined || folder === null) ? '' : String(folder);
            if (!text) {
                throw new Error('getDataFolder() returned nothing');
            }
            if (!/[\\\/]$/.test(text)) {
                text += '\\';
            }
            return text + LOG_FILE_NAME;
        });
    }

    function start() {
        log('started ' + snapshot());

        // The event the bridge addon will rely on. state is one of:
        // play, pause, unpause, stop, trackChanged, listReordered.
        listen('playbackState', function (state) {
            return 'state=' + oneLine(state);
        });
        // Extra context for the call-order questions. Harmless if the player
        // does not raise them.
        listen('playbackEnd', function () {
            return 'state=playbackEnd';
        });
        listen('seekChange', function () {
            return 'state=seekChange';
        });

        resolveLogPath().then(function (path) {
            logPath = path;
            var lines = waiting;
            waiting = [];
            lines.forEach(write);
            log('log_path="' + oneLine(path) + '"');
            toast('MM Probe is logging player events to ' + path);
        }).then(null, function (error) {
            report('no log file: ' + error);
            toast('MM Probe could not open its log file: ' + error);
        });
    }

    try {
        if (typeof window.whenReady === 'function') {
            window.whenReady(start);
        } else {
            start();
        }
    } catch (error) {
        report('startup failed: ' + error);
    }
})();
