/*
 * Toolbar action. MediaMonkey loads this file as an extension of actions.js,
 * so the action has to be created here or it is not registered.
 *
 * The menu is built at click time from GET /v1/state. Groups (grouporder)
 * are separated by MediaMonkey itself.
 */
(function () {
    'use strict';

    function bridgeClient() {
        var bridge = (typeof window !== 'undefined') ? window.mmAsioBridge : null;
        return (bridge && bridge.client) ? bridge.client : null;
    }

    function sameClsid(left, right) {
        return String(left || '').toLowerCase() === String(right || '').toLowerCase();
    }

    function item(title, order, group, fields) {
        var action = { title: title };
        var key;
        for (key in fields) {
            if (Object.prototype.hasOwnProperty.call(fields, key)) {
                action[key] = fields[key];
            }
        }
        return { action: action, order: order, grouporder: group };
    }

    function toast(text) {
        try {
            if (typeof uitools !== 'undefined' && uitools.toastMessage && typeof uitools.toastMessage.show === 'function') {
                uitools.toastMessage.show(text, { disableUndo: true });
            }
        } catch (ignored) { /* a toast is optional */ }
    }

    // `state` null means the output plugin is not selected. `commands` are the
    // clicks: selectDriver(driver), selectDevice(id), openPanel(), openLogs(), refresh().
    function buildSwitcherMenu(state, commands) {
        if (!state) {
            return [item('Bridge Inactive', 10, 10, { disabled: true })];
        }
        var items = [item('Status: ' + (state.status || 'Idle'), 10, 10, { disabled: true })];
        var drivers = state.drivers || [];
        drivers.forEach(function (driver, index) {
            var title = driver.description || driver.clsid;
            items.push(item(title, 10 + index, 20, {
                checked: sameClsid(driver.clsid, state.clsid),
                execute: function () {
                    commands.selectDriver(driver);
                }
            }));
        });

        var devices = [item('Windows default device', 10, 10, {
            checked: !state.wasapi_device_id,
            execute: function () {
                commands.selectDevice('');
            }
        })];
        (state.wasapi_devices || []).forEach(function (device, index) {
            var title = device.name || device.id;
            if (device.is_default) {
                title += ' (Windows default)';
            }
            devices.push(item(title, 20 + index, 10, {
                checked: device.id === state.wasapi_device_id,
                execute: function () {
                    commands.selectDevice(device.id);
                }
            }));
        });
        if (state.wasapi_device_available === false) {
            devices.push(item('Unavailable device (using Windows default)', 1000, 10, {
                checked: true,
                disabled: true
            }));
        }
        items.push(item('PCM Output Device', 10, 30, { submenu: devices }));
        items.push(item('Open ASIO Control Panel...', 10, 40, {
            execute: function () {
                commands.openPanel();
            }
        }));
        items.push(item('Open Logs Folder...', 20, 40, {
            execute: function () {
                commands.openLogs();
            }
        }));
        items.push(item('Refresh Drivers', 30, 40, {
            execute: function () {
                commands.refresh();
            }
        }));
        return items;
    }

    function showMenu(items) {
        try {
            if (typeof Menu === 'function') {
                var menu = new Menu(items);
                if (menu && typeof menu.show === 'function') {
                    menu.show();
                    return;
                }
            }
        } catch (ignored) { /* try the next opener */ }
        try {
            if (typeof uitools !== 'undefined' && typeof uitools.openPopupMenu === 'function') {
                uitools.openPopupMenu(items);
                return;
            }
        } catch (ignored) { /* the status toast below still reports the click */ }
        var header = items[0] && items[0].action ? items[0].action.title : 'ASIO DSD Bridge';
        toast(header);
    }

    function commandsFor(bridge, reopen) {
        return {
            selectDriver: function (driver) {
                var title = driver.description || driver.clsid;
                bridge.setDriver(driver.clsid).then(function () {
                    toast('ASIO driver: ' + title);
                }).then(null, function () {
                    toast('The ASIO driver could not be changed.');
                });
            },
            selectDevice: function (id) {
                bridge.setWasapiDevice(id).then(function () {
                    toast('The PCM device applies from the next track.');
                }).then(null, function () {
                    toast('The PCM device could not be changed.');
                });
            },
            openPanel: function () {
                bridge.openControlPanel().then(null, function () {
                    toast('The ASIO control panel could not be opened.');
                });
            },
            openLogs: function () {
                bridge.openLogsFolder().then(null, function () {
                    toast('The logs folder could not be opened.');
                });
            },
            refresh: function () {
                reopen();
            }
        };
    }

    function openSwitcher() {
        var bridge = bridgeClient();
        if (!bridge) {
            showMenu(buildSwitcherMenu(null, {}));
            return Promise.resolve();
        }
        return bridge.getState().then(function (state) {
            showMenu(buildSwitcherMenu(state, commandsFor(bridge, openSwitcher)));
        }).then(null, function () {
            showMenu(buildSwitcherMenu(null, {}));
        });
    }

    if (typeof window !== 'undefined') {
        window.mmAsioBridge = window.mmAsioBridge || {};
        window.mmAsioBridge.buildSwitcherMenu = buildSwitcherMenu;
    }

    var hostActions = (typeof actions !== 'undefined') ? actions : null;
    if (!hostActions && typeof window !== 'undefined') {
        window.actions = window.actions || {};
        hostActions = window.actions;
    }
    if (hostActions) {
        hostActions.asioDsdBridgeSwitcher = {
            title: function () {
                return 'ASIO DSD Bridge';
            },
            icon: 'asioDsdBridge',
            hotkeyAble: false,
            execute: function () {
                try {
                    openSwitcher().then(null, function () {});
                } catch (ignored) { /* the click must not reject */ }
            }
        };
    }

    // actions_add.js runs while actions.js is still loading, before the main
    // window layout exists. addToolButton asserts through window.myAlert when
    // its parent is missing, so the call has to wait until the control is there.
    function toolbarParentPresent() {
        var lookup = null;
        try {
            if (typeof qid === 'function') {
                lookup = qid;
            } else if (typeof window !== 'undefined' && typeof window.qid === 'function') {
                lookup = window.qid;
            }
        } catch (ignored) { /* the verifier has no MediaMonkey layout */ }
        if (lookup) {
            try {
                return !!lookup('righttoolbuttons');
            } catch (ignored) {
                return false;
            }
        }
        try {
            if (typeof document !== 'undefined' && typeof document.querySelector === 'function') {
                return !!document.querySelector('[data-id="righttoolbuttons"]');
            }
        } catch (ignored) { /* no document in this host */ }
        return true;
    }

    function installToolbarButton() {
        try {
            if (typeof uitools === 'undefined' || typeof uitools.addToolButton !== 'function') {
                return false;
            }
            if (typeof window !== 'undefined' && window.__mmAsioBridgeButton) {
                return true;
            }
            if (!toolbarParentPresent()) {
                return false;
            }
            var button = uitools.addToolButton('righttoolbuttons', 'asioDsdBridge', function () {
                if (hostActions && hostActions.asioDsdBridgeSwitcher) {
                    hostActions.asioDsdBridgeSwitcher.execute();
                }
            }, 'ASIO DSD Bridge', 'asioDsdBridgeSwitcher');
            if (typeof window !== 'undefined') {
                window.__mmAsioBridgeButton = button || true;
            }
            return true;
        } catch (ignored) {
            if (typeof window !== 'undefined') {
                window.__mmAsioBridgeButton = true;
            }
            return false;
        }
    }

    var toolbarTries = 0;

    function scheduleToolbarButton() {
        if (typeof window !== 'undefined' && window.__mmAsioBridgeButton) {
            return;
        }
        if (installToolbarButton()) {
            return;
        }
        toolbarTries += 1;
        if (toolbarTries === 1 && typeof window !== 'undefined' && typeof window.whenReady === 'function') {
            try {
                window.whenReady(scheduleToolbarButton);
                return;
            } catch (ignored) { /* the timer below covers a whenReady that throws */ }
        }
        if (toolbarTries > 40 || typeof setTimeout !== 'function') {
            return;
        }
        setTimeout(scheduleToolbarButton, 250);
    }

    scheduleToolbarButton();
})();
