// Runs tools/mm_probe/mmProbe/init.js under Node against a stand-in for the
// MediaMonkey addon API and checks the lines it logs.
//
// This verifies the addon's own logic (line format, ordering, error
// handling). It cannot verify that MediaMonkey's real API behaves like the
// stand-in; that is what the probe run on the test computer is for.
//
// Usage: node tests/test_mm_probe_addon.js

'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const source = fs.readFileSync(path.join(__dirname, '..', 'tools', 'mm_probe', 'mmProbe', 'init.js'), 'utf8');

const STAMP = /^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}Z \[addon\] /;

// Builds a fake MediaMonkey environment. `options` selects the failure to simulate.
function makeEnvironment(options) {
    const env = {
        files: {},       // path -> text appended so far
        appendCalls: [], // every saveTextToFileAsync call, in order
        toasts: [],
        listeners: {},   // event name -> handler
        ready: [],       // callbacks passed to window.whenReady
        current: { path: 'D:\\Music\\A1.flac' },
        next: { path: 'D:\\Music\\D1.dsf' },
        position: 0,
        pendingWrites: 0, // saveTextToFileAsync calls not yet settled
    };

    const player = {
        getCurrentTrack() { return env.current; },
        getNextTrack() {
            if (options.nextThrows) {
                throw new Error('no\nnext');
            }
            return env.next;
        },
        get trackPositionMS() { return env.position; },
        isPlaying: true,
        paused: false,
    };

    const app = {
        player,
        listen(object, eventName, handler) {
            assert.strictEqual(object, player);
            if (options.rejectEvent === eventName) {
                throw new Error('unknown event');
            }
            env.listeners[eventName] = handler;
        },
        filesystem: {
            getDataFolder() {
                if (options.noDataFolder) {
                    return '';
                }
                const folder = options.folderWithoutSeparator ? 'C:\\Users\\T\\AppData\\Roaming\\MediaMonkey5'
                    : 'C:\\Users\\T\\AppData\\Roaming\\MediaMonkey5\\';
                return options.asyncDataFolder ? Promise.resolve(folder) : folder;
            },
            saveTextToFileAsync(file, text, params) {
                env.appendCalls.push({ file, text, params });
                if (options.writeFails) {
                    return Promise.reject(new Error('disk full'));
                }
                // Resolve later, and the first write latest, so ordering depends on the addon's own chaining.
                const delay = env.appendCalls.length === 1 ? 20 : 1;
                env.pendingWrites += 1;
                return new Promise((resolve) => setTimeout(() => {
                    env.files[file] = (env.files[file] || '') + text;
                    env.pendingWrites -= 1;
                    resolve();
                }, delay));
            },
        },
    };

    const window = {};
    if (!options.noWhenReady) {
        window.whenReady = (callback) => env.ready.push(callback);
    }

    env.context = vm.createContext({
        app,
        window,
        uitools: { toastMessage: { show(text, params) { env.toasts.push({ text, params }); } } },
        console: { log() {}, error() {} },
        Promise,
        setTimeout,
    });
    return env;
}

function run(env) {
    vm.runInContext(source, env.context, { filename: 'init.js' });
    env.ready.forEach((callback) => callback());
}

// Waits until the addon has nothing left to write: no write in flight and no
// new write started over several consecutive polls. Does not depend on how
// long a timer tick is.
async function settle(env) {
    let quiet = 0;
    let seen = -1;
    while (quiet < 4) {
        await new Promise((resolve) => setTimeout(resolve, 5));
        if (env.pendingWrites === 0 && env.appendCalls.length === seen) {
            quiet += 1;
        } else {
            quiet = 0;
            seen = env.appendCalls.length;
        }
    }
}

function linesOf(env, file) {
    const text = env.files[file] || '';
    assert.ok(text === '' || text.endsWith('\r\n'), 'every line ends with CRLF');
    return text.split('\r\n').filter((line) => line.length > 0);
}

const LOG = 'C:\\Users\\T\\AppData\\Roaming\\MediaMonkey5\\probe_addon.log';

const tests = {
    async 'logs player events in order with current and next paths'() {
        const env = makeEnvironment({});
        run(env);
        assert.strictEqual(typeof env.listeners.playbackState, 'function');

        // Events raised before the log path is resolved must not be lost or reordered.
        env.listeners.playbackState('play');
        env.current = { path: 'D:\\Music\\D1.dsf' };
        env.next = null;
        env.position = 1234;
        env.listeners.playbackState('trackChanged');
        await settle(env);
        env.listeners.playbackState('stop');
        await settle(env);

        const lines = linesOf(env, LOG);
        lines.forEach((line) => assert.match(line, STAMP));
        const bodies = lines.map((line) => line.replace(STAMP, ''));

        assert.ok(bodies[0].startsWith('started current="D:\\Music\\A1.flac" next="D:\\Music\\D1.dsf"'), bodies[0]);
        const play = bodies.indexOf('state=play current="D:\\Music\\A1.flac" next="D:\\Music\\D1.dsf" position_ms=0 playing=true paused=false');
        const changed = bodies.indexOf('state=trackChanged current="D:\\Music\\D1.dsf" next="" position_ms=1234 playing=true paused=false');
        const stop = bodies.indexOf('state=stop current="D:\\Music\\D1.dsf" next="" position_ms=1234 playing=true paused=false');
        assert.ok(play > 0, 'play line present');
        assert.ok(changed > play, 'trackChanged follows play');
        assert.ok(stop > changed, 'stop follows trackChanged');
        assert.ok(bodies.includes('listening event=playbackState'));
        assert.ok(bodies.includes('log_path="' + LOG + '"'));

        // Every write is an append to the one log file.
        assert.ok(env.appendCalls.length >= lines.length);
        env.appendCalls.forEach((call) => {
            assert.strictEqual(call.file, LOG);
            // The object comes from another realm, so compare its content, not its prototype.
            assert.deepStrictEqual(Object.entries(call.params), [['append', true]]);
            assert.ok(call.text.endsWith('\r\n'));
            assert.strictEqual(call.text.indexOf('\n'), call.text.length - 1, 'one line per write');
        });

        // File order equals the order the lines were produced in.
        assert.deepStrictEqual(lines, env.appendCalls.map((call) => call.text.slice(0, -2)));

        assert.strictEqual(env.toasts.length, 1);
        assert.strictEqual(env.toasts[0].text, 'MM Probe is logging player events to ' + LOG);
        assert.deepStrictEqual(Object.entries(env.toasts[0].params), [['disableUndo', true]]);
    },

    async 'accepts a data folder without a trailing separator or delivered as a promise'() {
        for (const options of [{ folderWithoutSeparator: true }, { asyncDataFolder: true },
            { folderWithoutSeparator: true, asyncDataFolder: true }]) {
            const env = makeEnvironment(options);
            run(env);
            await settle(env);
            assert.deepStrictEqual(Object.keys(env.files), [LOG]);
        }
    },

    async 'starts without window.whenReady'() {
        const env = makeEnvironment({ noWhenReady: true });
        run(env);
        await settle(env);
        assert.ok(linesOf(env, LOG).length > 0);
        assert.strictEqual(typeof env.listeners.playbackState, 'function');
    },

    async 'keeps each event on one line when a call fails or a path has odd characters'() {
        const env = makeEnvironment({ nextThrows: true });
        run(env);
        env.current = { path: 'D:\\Music\\He said "hi"\r\n.dsf' };
        env.listeners.playbackState('track\nChanged');
        await settle(env);

        const bodies = linesOf(env, LOG).map((line) => line.replace(STAMP, ''));
        const line = bodies.find((body) => body.startsWith('state=track Changed '));
        assert.ok(line, 'event line present');
        assert.ok(line.includes('current="D:\\Music\\He said  hi   .dsf"'), line);
        assert.ok(line.includes('next="<error Error: no next>"'), line);
    },

    async 'an event the player does not know is recorded and the others still work'() {
        const env = makeEnvironment({ rejectEvent: 'seekChange' });
        run(env);
        env.listeners.playbackState('pause');
        await settle(env);

        const bodies = linesOf(env, LOG).map((line) => line.replace(STAMP, ''));
        assert.ok(bodies.includes('cannot listen event=seekChange error="Error: unknown event"'));
        assert.ok(bodies.some((body) => body.startsWith('state=pause ')));
        assert.strictEqual(env.listeners.seekChange, undefined);
    },

    async 'reports a missing data folder in a toast and does not throw'() {
        const env = makeEnvironment({ noDataFolder: true });
        run(env);
        env.listeners.playbackState('play');
        await settle(env);
        assert.strictEqual(env.appendCalls.length, 0);
        assert.strictEqual(env.toasts.length, 1);
        assert.ok(env.toasts[0].text.startsWith('MM Probe could not open its log file'), env.toasts[0].text);
    },

    async 'a failing write does not stop later writes or raise an unhandled rejection'() {
        const env = makeEnvironment({ writeFails: true });
        run(env);
        env.listeners.playbackState('play');
        env.listeners.playbackState('stop');
        await settle(env);
        // started + three "listening" lines + log_path + two events, each attempted once.
        assert.strictEqual(env.appendCalls.length, 7);
    },
};

process.on('unhandledRejection', (reason) => {
    console.error('unhandled rejection: ' + reason);
    process.exit(1);
});

(async () => {
    let failed = 0;
    for (const [name, test] of Object.entries(tests)) {
        try {
            await test();
            console.log('ok   - ' + name);
        } catch (error) {
            failed += 1;
            console.log('FAIL - ' + name);
            console.log(error && error.stack ? error.stack : error);
        }
    }
    console.log(failed === 0 ? 'all addon tests passed' : failed + ' addon test(s) failed');
    process.exit(failed === 0 ? 0 : 1);
})();
