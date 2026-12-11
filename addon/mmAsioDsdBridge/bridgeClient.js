/*
 * Talks to out_asio_bridge.dll on 127.0.0.1. The plugin writes session.json
 * (port, token, pid) under %LOCALAPPDATA%\mm-asio-dsd-bridge. A failed request
 * reads that file again, because MediaMonkey does not always restart the
 * plugin in the same process.
 *
 * The token is a request header only. It is never written into a log message.
 */
(function (root) {
    'use strict';

    var SESSION_NAME = 'mm-asio-dsd-bridge\\session.json';

    function asPromise(value) {
        if (value && typeof value.then === 'function') {
            return value;
        }
        return Promise.resolve(value);
    }

    function appObject() {
        return (typeof app !== 'undefined') ? app : null;
    }

    function filesystemOf(options) {
        if (options && options.filesystem) {
            return options.filesystem;
        }
        var host = appObject();
        return host ? host.filesystem : null;
    }

    function utilsOf(options) {
        if (options && options.utils) {
            return options.utils;
        }
        var host = appObject();
        return host ? host.utils : null;
    }

    function fetchOf(options) {
        if (options && options.fetch) {
            return options.fetch;
        }
        return (typeof fetch === 'function') ? fetch : null;
    }

    function tryCall(object, method, arg) {
        try {
            if (object && typeof object[method] === 'function') {
                return object[method](arg);
            }
        } catch (ignored) { /* this build of MediaMonkey does not have the method */ }
        return undefined;
    }

    function joinSession(folder) {
        var text = folder == null ? '' : String(folder).replace(/\//g, '\\');
        text = text.replace(/\\+$/, '');
        if (!text) {
            return '';
        }
        if (/\\session\.json$/i.test(text)) {
            return text;
        }
        return text + '\\' + SESSION_NAME;
    }

    function localFromDataFolder(folder) {
        var text = folder == null ? '' : String(folder).replace(/\//g, '\\');
        var match = text.match(/^(.*\\AppData)\\/i);
        if (!match) {
            return '';
        }
        return match[1] + '\\Local';
    }

    function createClient(options) {
        var cached = null;

        function remember(value) {
            return asPromise(value).then(function (text) {
                return joinSession(text);
            }, function () {
                return '';
            });
        }

        function sessionCandidates() {
            var filesystem = filesystemOf(options);
            var utils = utilsOf(options);
            var pending = [];
            var names = ['LocalAppData', 'localAppData', 'LOCALAPPDATA'];
            var index;
            for (index = 0; index < names.length; index += 1) {
                pending.push(remember(tryCall(filesystem, 'getSpecialFolderPath', names[index])));
                pending.push(remember(tryCall(utils, 'getSpecialFolder', names[index])));
                pending.push(remember(tryCall(filesystem, 'getSpecialFolder', names[index])));
            }
            try {
                if (utils && typeof utils.getRegistryValue === 'function') {
                    pending.push(remember(utils.getRegistryValue(
                        'HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Folders',
                        'Local AppData')));
                }
            } catch (ignored) { /* registry read is a fallback */ }
            pending.push(asPromise(tryCall(filesystem, 'getDataFolder')).then(function (folder) {
                return joinSession(localFromDataFolder(folder));
            }, function () {
                return '';
            }));

            return Promise.all(pending).then(function (paths) {
                var unique = [];
                var seen = {};
                paths.forEach(function (path) {
                    if (!path || seen[path.toLowerCase()]) {
                        return;
                    }
                    seen[path.toLowerCase()] = true;
                    unique.push(path);
                });
                return unique;
            });
        }

        function readText(path) {
            var filesystem = filesystemOf(options);
            if (!filesystem || typeof filesystem.loadTextFromFileAsync !== 'function') {
                return Promise.reject(new Error('no filesystem'));
            }
            return asPromise(filesystem.loadTextFromFileAsync(path));
        }

        function parseSession(text) {
            // An empty or partial read is "Unexpected end of JSON input".
            // MediaMonkey shows a throw inside this callback as an application error.
            var json;
            try {
                json = JSON.parse(String(text == null ? '' : text));
            } catch (ignored) {
                return null;
            }
            if (!json || typeof json !== 'object') {
                return null;
            }
            var port = Number(json.port);
            var token = json.token == null ? '' : String(json.token);
            if (!Number.isInteger(port) || port < 1 || port > 65535) {
                return null;
            }
            if (!/^[0-9a-fA-F]{64}$/.test(token)) {
                return null;
            }
            return { port: port, token: token };
        }

        function readSession(force) {
            if (cached && !force) {
                return Promise.resolve(cached);
            }
            return sessionCandidates().then(function (paths) {
                var chain = Promise.resolve(null);
                paths.forEach(function (path) {
                    chain = chain.then(function (found) {
                        if (found) {
                            return found;
                        }
                        return readText(path).then(function (text) {
                            try {
                                return parseSession(text);
                            } catch (ignored) {
                                return null;
                            }
                        }, function () {
                            return null;
                        });
                    });
                });
                return chain;
            }).then(function (session) {
                cached = session;
                return session;
            });
        }

        function stripToken(text, token) {
            if (!token) {
                return text;
            }
            var lower = text.toLowerCase();
            var needle = token.toLowerCase();
            var out = '';
            var index = 0;
            while (index < text.length) {
                var at = lower.indexOf(needle, index);
                if (at < 0) {
                    out += text.slice(index);
                    break;
                }
                out += text.slice(index, at) + '[REDACTED]';
                index = at + needle.length;
            }
            return out;
        }

        // A throw inside a MediaMonkey promise callback becomes the startup
        // exception dialog and the track notification is dropped. fetch throws
        // TypeError('Failed to fetch') when the plugin is not listening yet.
        // Return a rejection instead of throwing.
        function rejectFetch(error) {
            if (error && typeof error.message === 'string' && error.message) {
                return Promise.reject(error);
            }
            return Promise.reject(new Error('Failed to fetch'));
        }

        function request(method, path, body, allowRetry) {
            var doFetch = fetchOf(options);
            if (!doFetch) {
                return Promise.reject(new Error('fetch is not available'));
            }
            return readSession(allowRetry === false).then(function (session) {
                if (!session) {
                    return Promise.reject(new Error('no session'));
                }
                var headers = { 'X-Bridge-Token': session.token };
                var payload;
                if (body !== undefined) {
                    headers['Content-Type'] = 'application/json';
                    payload = JSON.stringify(body);
                }
                var pending;
                try {
                    pending = doFetch('http://127.0.0.1:' + session.port + path, {
                        method: method,
                        headers: headers,
                        body: payload,
                        cache: 'no-store'
                    });
                } catch (error) {
                    return rejectFetch(error);
                }
                return asPromise(pending).then(function (response) {
                    if (!response.ok) {
                        var error = new Error('HTTP ' + response.status);
                        error.status = response.status;
                        return Promise.reject(error);
                    }
                    return asPromise(response.text()).then(function (text) {
                        if (!text) {
                            return {};
                        }
                        return JSON.parse(text);
                    });
                });
            }).then(null, function (error) {
                if (allowRetry === false) {
                    return rejectFetch(error);
                }
                cached = null;
                return request(method, path, body, false).then(function (result) {
                    // The first attempt failed and the file we just read worked.
                    // Logged without the token, and without another retry loop.
                    postLog('Info', 'session reconnect', true).then(null, function () {});
                    return result;
                });
            });
        }

        function postLog(level, msg, alreadyStripped) {
            return readSession(false).then(function (session) {
                var text = alreadyStripped ? String(msg) : stripToken(String(msg), session ? session.token : '');
                return request('POST', '/v1/log', { level: level, msg: text }, false);
            }, function () {
                return null;
            });
        }

        return {
            notifyTrack: function (path, nextPath) {
                var body = { path: path == null ? '' : String(path) };
                if (nextPath) {
                    body.next_path = String(nextPath);
                }
                return request('POST', '/v1/track', body);
            },
            getState: function () {
                return request('GET', '/v1/state');
            },
            setDriver: function (clsid) {
                return request('POST', '/v1/driver', { clsid: String(clsid) });
            },
            setWasapiDevice: function (id) {
                return request('POST', '/v1/wasapi-device', { id: id == null ? '' : String(id) });
            },
            openControlPanel: function () {
                return request('POST', '/v1/control-panel', {});
            },
            openLogsFolder: function () {
                return request('POST', '/v1/open-logs', {});
            },
            // Fire-and-forget. A missing plugin must not reject.
            log: function (level, msg) {
                try {
                    postLog(String(level || 'Info'), msg == null ? '' : String(msg), false).then(null, function () {});
                } catch (ignored) { /* logging never breaks the player */ }
            }
        };
    }

    root.mmAsioBridge = root.mmAsioBridge || {};
    root.mmAsioBridge.createClient = createClient;
    if (!root.mmAsioBridge.client) {
        root.mmAsioBridge.client = createClient();
    }
})(typeof window !== 'undefined' ? window : globalThis);
