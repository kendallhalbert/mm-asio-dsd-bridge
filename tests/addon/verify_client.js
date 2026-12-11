// Loads the addon against a stand-in for MediaMonkey and a real loopback HTTP
// server, and checks the bodies match out_asio_bridge.dll's contract.
//
// Usage: node tests/addon/verify_client.js

'use strict';

const assert = require('assert');
const fs = require('fs');
const http = require('http');
const path = require('path');
const vm = require('vm');

const addonDir = path.join(__dirname, '..', '..', 'addon', 'mmAsioDsdBridge');
const TOKEN = 'ab'.repeat(32);
const CLSID = '{426061F8-AE6F-457B-9CEB-DF937A008053}';
const DATA_FOLDER = 'C:\\Users\\Ken\\AppData\\Roaming\\MediaMonkey5';
const SESSION_PATH = 'C:\\Users\\Ken\\AppData\\Local\\mm-asio-dsd-bridge\\session.json';

let unhandled = null;
process.on('unhandledRejection', (error) => {
    unhandled = error;
});

function load(context, filename) {
    const source = fs.readFileSync(path.join(addonDir, filename), 'utf8');
    vm.runInContext(source, context, { filename });
}

function sessionJson(port, token) {
    return JSON.stringify({ port, token, pid: 1 });
}

async function settle(count) {
    let quiet = 0;
    let seen = -1;
    while (quiet < 4) {
        await new Promise((resolve) => setTimeout(resolve, 20));
        const now = count();
        if (now === seen) {
            quiet += 1;
        } else {
            quiet = 0;
            seen = now;
        }
    }
}

async function main() {
    const requests = [];
    const server = http.createServer(async (req, res) => {
        const chunks = [];
        for await (const chunk of req) {
            chunks.push(chunk);
        }
        const body = Buffer.concat(chunks).toString('utf8');
        requests.push({
            method: req.method,
            url: req.url,
            token: req.headers['x-bridge-token'] || '',
            body,
        });
        const payload = JSON.stringify({
            ok: true,
            status: 'Idle',
            clsid: CLSID,
            log_level: 'Info',
            drivers: [{ clsid: CLSID, description: 'iFi', bitness: 64 }],
            wasapi_device_id: '',
            wasapi_devices: [{ id: '{0.0.0.00000000}.{AAA}', name: 'Speakers', is_default: true }],
            wasapi_device_available: true,
            addon_connected: true,
            route_source: 'none',
        });
        res.writeHead(200, {
            'Content-Type': 'application/json',
            'Content-Length': Buffer.byteLength(payload),
            Connection: 'close',
        });
        res.end(payload);
    });
    await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
    const livePort = server.address().port;

    let reads = 0;
    const filesystem = {
        getDataFolder() {
            return DATA_FOLDER;
        },
        loadTextFromFileAsync(file) {
            assert.strictEqual(file, SESSION_PATH);
            reads += 1;
            // The first read is a dead plugin. The client must re-read the file.
            const port = reads === 1 ? 1 : livePort;
            return Promise.resolve(sessionJson(port, TOKEN));
        },
    };

    const window = {};
    const context = vm.createContext({ window, fetch, console, Promise });
    load(context, 'bridgeClient.js');
    const client = window.mmAsioBridge.createClient({ filesystem, fetch });

    await client.notifyTrack('S:\\Album\\01.dsf', 'S:\\Album\\02.dsf');
    await settle(() => requests.length);
    assert.ok(reads >= 2, 'a failed connection re-reads session.json');
    const tracked = requests.filter((call) => call.url === '/v1/track');
    assert.strictEqual(tracked.length, 1);
    assert.strictEqual(tracked[0].method, 'POST');
    assert.strictEqual(tracked[0].token, TOKEN);
    assert.deepStrictEqual(JSON.parse(tracked[0].body), {
        path: 'S:\\Album\\01.dsf',
        next_path: 'S:\\Album\\02.dsf',
    });

    for (const next of ['', null, undefined]) {
        const before = requests.length;
        await client.notifyTrack('S:\\Album\\01.dsf', next);
        const added = requests.slice(before).filter((call) => call.url === '/v1/track');
        assert.strictEqual(added.length, 1);
        const call = added[0];
        assert.strictEqual(call.url, '/v1/track');
        const body = JSON.parse(call.body);
        assert.strictEqual(body.path, 'S:\\Album\\01.dsf');
        assert.strictEqual(Object.prototype.hasOwnProperty.call(body, 'next_path'), false);
    }

    const state = await client.getState();
    assert.strictEqual(state.status, 'Idle');
    assert.strictEqual(requests.filter((call) => call.url === '/v1/state').at(-1).method, 'GET');

    await client.setDriver(CLSID);
    assert.deepStrictEqual(JSON.parse(requests.at(-1).body), { clsid: CLSID });
    assert.strictEqual(requests.at(-1).url, '/v1/driver');

    await client.setWasapiDevice('{0.0.0.00000000}.{AAA}');
    assert.deepStrictEqual(JSON.parse(requests.at(-1).body), { id: '{0.0.0.00000000}.{AAA}' });
    await client.setWasapiDevice('');
    assert.deepStrictEqual(JSON.parse(requests.at(-1).body), { id: '' });
    assert.strictEqual(requests.at(-1).url, '/v1/wasapi-device');

    await client.openControlPanel();
    assert.strictEqual(requests.at(-1).url, '/v1/control-panel');
    assert.strictEqual(requests.at(-1).method, 'POST');
    await client.openLogsFolder();
    assert.strictEqual(requests.at(-1).url, '/v1/open-logs');

    requests.length = 0;
    client.log('Info', 'bearer ' + TOKEN + ' in an addon message');
    await settle(() => requests.length);
    const logged = requests.find((call) => call.url === '/v1/log');
    assert.ok(logged, 'POST /v1/log was sent');
    assert.strictEqual(logged.token, TOKEN);
    const loggedBody = JSON.parse(logged.body);
    assert.strictEqual(loggedBody.level, 'Info');
    assert.ok(loggedBody.msg.includes('[REDACTED]'));
    assert.strictEqual(loggedBody.msg.includes(TOKEN), false);
    assert.strictEqual(logged.body.toLowerCase().includes(TOKEN.toLowerCase()), false);

    const menuWindow = { actions: {} };
    const shown = [];
    function Menu(items) {
        this.items = items;
    }
    Menu.prototype.show = function show() {
        shown.push(this.items);
    };
    const toolButtons = [];
    const menuContext = vm.createContext({
        window: menuWindow,
        actions: menuWindow.actions,
        uitools: {
            addToolButton(parent, icon, click, tooltip, actionName) {
                toolButtons.push({ parent, icon, click, tooltip, actionName });
                return { id: 'button' };
            },
            toastMessage: { show() {} },
        },
        Menu,
        console,
        Promise,
    });
    menuContext.window = menuWindow;
    load(menuContext, 'actions_add.js');
    assert.strictEqual(typeof menuWindow.actions.asioDsdBridgeSwitcher.execute, 'function');
    assert.strictEqual(menuWindow.actions.asioDsdBridgeSwitcher.title(), 'ASIO DSD Bridge');
    assert.strictEqual(toolButtons.length, 1);
    assert.strictEqual(toolButtons[0].parent, 'righttoolbuttons');
    assert.strictEqual(toolButtons[0].actionName, 'asioDsdBridgeSwitcher');

    const lateWindow = {};
    const lateButtons = [];
    const lateReady = [];
    let parentExists = false;
    const lateContext = vm.createContext({
        window: lateWindow,
        actions: {},
        qid(id) {
            return id === 'righttoolbuttons' && parentExists ? { id } : null;
        },
        uitools: {
            addToolButton(parent) {
                lateButtons.push(parent);
            },
        },
        setTimeout(fn) {
            lateReady.push(fn);
        },
        console,
        Promise,
    });
    lateContext.window = lateWindow;
    lateContext.window.whenReady = (callback) => lateReady.push(callback);
    load(lateContext, 'actions_add.js');
    assert.strictEqual(lateButtons.length, 0, 'addToolButton waits until righttoolbuttons exists');
    parentExists = true;
    assert.ok(lateReady.length >= 1);
    lateReady[0]();
    assert.deepStrictEqual(lateButtons, ['righttoolbuttons']);

    const inactive = menuWindow.mmAsioBridge.buildSwitcherMenu(null, {});
    assert.strictEqual(inactive[0].action.title, 'Bridge Inactive');
    assert.strictEqual(inactive[0].action.disabled, true);

    let picked = null;
    const commands = {
        selectDriver(driver) { picked = driver.clsid; },
        selectDevice(id) { picked = 'device:' + id; },
        openPanel() { picked = 'panel'; },
        openLogs() { picked = 'logs'; },
        refresh() { picked = 'refresh'; },
    };
    const built = menuWindow.mmAsioBridge.buildSwitcherMenu({
        status: 'DSD64 Native (MSB1)',
        clsid: CLSID.toLowerCase(),
        drivers: [
            { clsid: CLSID, description: 'iFi' },
            { clsid: '{232685C6-6548-49D8-846D-4141A3EF7560}', description: 'ASIO4ALL' },
        ],
        wasapi_device_id: '',
        wasapi_device_available: true,
        wasapi_devices: [{ id: '{0.0.0.00000000}.{AAA}', name: 'Speakers', is_default: true }],
    }, commands);
    assert.strictEqual(built[0].action.title, 'Status: DSD64 Native (MSB1)');
    assert.strictEqual(built[0].action.disabled, true);
    const ifi = built.find((entry) => entry.action.title === 'iFi');
    assert.strictEqual(ifi.action.checked, true);
    ifi.action.execute();
    assert.strictEqual(picked, CLSID);
    const asio4all = built.find((entry) => entry.action.title === 'ASIO4ALL');
    assert.strictEqual(asio4all.action.checked, false);
    const pcm = built.find((entry) => entry.action.title === 'PCM Output Device');
    const windowsDefault = pcm.action.submenu.find((entry) => entry.action.title === 'Windows default device');
    assert.strictEqual(windowsDefault.action.checked, true);
    const speakers = pcm.action.submenu.find((entry) => entry.action.title === 'Speakers (Windows default)');
    assert.strictEqual(speakers.action.checked, false);
    speakers.action.execute();
    assert.strictEqual(picked, 'device:{0.0.0.00000000}.{AAA}');
    pcm.action.submenu.find((entry) => entry.action.title === 'Windows default device').action.execute();
    assert.strictEqual(picked, 'device:');
    built.find((entry) => entry.action.title === 'Open ASIO Control Panel...').action.execute();
    assert.strictEqual(picked, 'panel');
    built.find((entry) => entry.action.title === 'Open Logs Folder...').action.execute();
    assert.strictEqual(picked, 'logs');
    built.find((entry) => entry.action.title === 'Refresh Drivers').action.execute();
    assert.strictEqual(picked, 'refresh');

    const unavailable = menuWindow.mmAsioBridge.buildSwitcherMenu({
        status: 'WASAPI PCM',
        clsid: '',
        drivers: [],
        wasapi_device_id: '{0.0.0.00000000}.{GONE}',
        wasapi_device_available: false,
        wasapi_devices: [],
    }, commands);
    const missing = unavailable.find((entry) => entry.action.title === 'PCM Output Device')
        .action.submenu.find((entry) => entry.action.title === 'Unavailable device (using Windows default)');
    assert.strictEqual(missing.action.checked, true);
    assert.strictEqual(missing.action.disabled, true);
    assert.strictEqual(missing.action.execute, undefined);

    const player = {
        current: { path: 'D:\\Music\\A.dsf' },
        next: { path: 'D:\\Music\\B.flac' },
    };
    const ready = [];
    const listeners = {};
    const playerWindow = {};
    let requireCalls = 0;
    const playerContext = vm.createContext({
        window: playerWindow,
        app: {
            player: {
                getCurrentTrack() { return player.current; },
                getNextTrack() { return player.next; },
            },
            listen(object, eventName, handler) {
                assert.strictEqual(object, this.player);
                listeners[eventName] = handler;
            },
            filesystem,
        },
        fetch,
        localRequirejs() {
            requireCalls += 1;
        },
        console,
        Promise,
    });
    playerContext.window.whenReady = (callback) => ready.push(callback);
    const beforeTracks = requests.filter((call) => call.url === '/v1/track').length;
    load(playerContext, 'bridgeClient.js');
    load(playerContext, 'init.js');
    assert.strictEqual(ready.length, 1);
    ready[0]();
    await settle(() => requests.length);
    const startup = requests.filter((call) => call.url === '/v1/track').slice(beforeTracks);
    assert.strictEqual(startup.length, 1);
    assert.deepStrictEqual(JSON.parse(startup[0].body), {
        path: 'D:\\Music\\A.dsf',
        next_path: 'D:\\Music\\B.flac',
    });
    assert.ok(requests.some((call) => call.url === '/v1/log' && JSON.parse(call.body).msg === 'startup session attach'));

    const afterStartup = requests.filter((call) => call.url === '/v1/track').length;
    listeners.playbackState('pause');
    await settle(() => requests.length);
    assert.strictEqual(requests.filter((call) => call.url === '/v1/track').length, afterStartup);

    player.next = null;
    listeners.playbackState('trackChanged');
    await settle(() => requests.length);
    const changed = requests.filter((call) => call.url === '/v1/track').at(-1);
    const changedBody = JSON.parse(changed.body);
    assert.strictEqual(changedBody.path, 'D:\\Music\\A.dsf');
    assert.strictEqual(Object.prototype.hasOwnProperty.call(changedBody, 'next_path'), false);

    listeners.playbackState('play');
    listeners.playbackState('listReordered');
    await settle(() => requests.length);
    const trackPosts = requests.filter((call) => call.url === '/v1/track');
    assert.ok(trackPosts.length >= afterStartup + 3);
    assert.strictEqual(requireCalls, 0, 'playback does not call localRequirejs');

    await new Promise((resolve) => server.close(resolve));
    client.log('Info', 'plugin is gone');
    await new Promise((resolve) => setTimeout(resolve, 50));
    assert.strictEqual(unhandled, null);

    // MediaMonkey's fetch throws when the port is closed, and a throw inside a
    // promise callback is what raises the startup exception dialog.
    unhandled = null;
    const throwingFilesystem = {
        getDataFolder() {
            return DATA_FOLDER;
        },
        loadTextFromFileAsync() {
            return Promise.resolve(sessionJson(1, TOKEN));
        },
    };
    function throwingFetch() {
        throw new TypeError('Failed to fetch');
    }
    const quiet = window.mmAsioBridge.createClient({ filesystem: throwingFilesystem, fetch: throwingFetch });
    await assert.rejects(() => quiet.notifyTrack('S:\\Album\\01.dsf'), TypeError);

    const emptyReads = [];
    const emptyClient = window.mmAsioBridge.createClient({
        filesystem: {
            getDataFolder() {
                return DATA_FOLDER;
            },
            loadTextFromFileAsync(file) {
                emptyReads.push(file);
                if (emptyReads.length === 1) {
                    return Promise.resolve('');
                }
                return Promise.resolve('<html><meta http-equiv="cache-control">');
            },
        },
        fetch: throwingFetch,
    });
    await assert.rejects(() => emptyClient.getState(), /no session/);
    let logThrew = false;
    try {
        quiet.log('Info', 'startup session attach');
    } catch (error) {
        logThrew = error;
    }
    assert.strictEqual(logThrew, false);
    const quietReady = [];
    const quietWindow = {};
    const quietContext = vm.createContext({
        window: quietWindow,
        app: {
            player: {
                getCurrentTrack() { return { path: 'D:\\Music\\A.dsf' }; },
                getNextTrack() { return null; },
            },
            listen() {},
            filesystem: throwingFilesystem,
        },
        fetch: throwingFetch,
        localRequirejs() {},
        console,
        Promise,
    });
    quietContext.window.whenReady = (callback) => quietReady.push(callback);
    load(quietContext, 'bridgeClient.js');
    load(quietContext, 'init.js');
    let startupThrew = false;
    try {
        quietReady[0]();
    } catch (error) {
        startupThrew = error;
    }
    assert.strictEqual(startupThrew, false);
    await new Promise((resolve) => setTimeout(resolve, 50));
    assert.strictEqual(unhandled, null);
}

main().catch((error) => {
    console.error(error);
    process.exit(1);
});
