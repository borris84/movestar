/*
 * Movestar: on-device UI.
 *
 * dsp.so owns the connection and decides what is actually on the air; this file
 * says what the user wants and shows and speaks what is happening.
 *
 * The host keeps calling tick() after the tool is parked in the background and
 * sets globalThis.overtakeParked while it does (drawing calls are no-ops then).
 */

import { MoveBack, MoveMainButton, MoveMainKnob, MovePlay, MoveDelete, MovePad1,
    Black, DarkGrey, Red, Green, WhiteLedOff, WhiteLedDim, WhiteLedBright }
    from '/data/UserData/schwung/shared/constants.mjs';
import { decodeDelta, setLED, setButtonLED }
    from '/data/UserData/schwung/shared/input_filter.mjs';
import { announce } from '/data/UserData/schwung/shared/screen_reader.mjs';
import { drawMenuHeader, drawMenuList, drawMenuFooter }
    from '/data/UserData/schwung/shared/menu_layout.mjs';

const MODULE_DIR = '/data/UserData/schwung/modules/tools/movestar';
const STATE_DIR = MODULE_DIR + '/state';
const SETTINGS_PATH = STATE_DIR + '/ui-settings.json';
const CONFIG_PATH = MODULE_DIR + '/config.json';

const PTT_PADS = [0, 1, 2, 3, 4, 5, 6, 7].map((i) => MovePad1 + i); /* bottom row */
const HOST_STATE_REFRESH_MS = 200; /* the DSP unkeys if it hears nothing for 1.5 s */
const STATUS_POLL_MS = 100;

/* Values of status.link and status.tx */
const LINK_IDLE = 0, LINK_PREPARING = 1, LINK_UP = 4;
const TX_IDLE = 0, TX_ON = 3;
/* status.why: reasons the DSP ended a transmission by itself */
const WHY_STALLED = 3, WHY_TIMEOUT = 4;

const PLAY_MODES = ['Latching', 'Momentary', 'Off'];
const PAD_MODES = ['Momentary', 'Latching', 'Off'];

let selected = 0;
let status = {};
let settings = { node: '', play: 0, pad: 0, duck: 1 };
let favorites = [];
let needsRedraw = true;
let duckPending = false;

/* What the user is doing with the PTT controls. */
let latched = { play: false, pad: false };
let held = { play: false, pads: {} };
let keyId = 0;          /* 0 = not keyed; each new press gets a new number */
let nextKeyId = 1;

let lastHostState = '';
let lastHostStateAt = 0;
let lastPollAt = 0;
let seen = null;        /* last status values acted upon */
let waiting = [];       /* announcements held back while transmitting */

/* "506316" -> "5 0 6 3 1 6", so node numbers are never read as whole numbers. */
function speakDigits(text) {
    return String(text).split('').join(' ');
}

function labelFor(node) {
    const f = favorites.filter((x) => x.node === node)[0];
    return f ? f.label : '';
}

function speakNode(node) {
    const label = labelFor(node);
    return 'node ' + speakDigits(node) + (label ? ', ' + label : '');
}

function num(key) {
    const v = parseInt(status[key], 10);
    return isNaN(v) ? 0 : v;
}

/* ---- speech --------------------------------------------------------------- */

/* Speech can come out of the speaker and into the mic, so nothing is spoken
 * while the user is keyed or the DSP is transmitting. */
function onAir() {
    return keyId !== 0 || num('tx') !== TX_IDLE;
}

function speakNow(text) {
    if (globalThis.overtakeParked) {
        /* announce() is silent while parked */
        if (typeof host_send_screenreader === 'function') host_send_screenreader(text);
    } else {
        announce(text);
    }
}

/* Status news: kept until the air is clear. */
function say(text) {
    if (onAir()) waiting.push(text);
    else speakNow(text);
}

/* Navigation feedback: simply skipped while on the air. */
function sayNav(text) {
    if (!onAir()) speakNow(text);
}

/* ---- talking to the DSP --------------------------------------------------- */

/* A plain write can be dropped while the tool is in the foreground, so anything
 * the user did is sent in the blocking form. */
function send(key, value) {
    if (typeof host_module_set_param_blocking === 'function') {
        host_module_set_param_blocking(key, String(value), 200);
    } else {
        host_module_set_param(key, String(value));
    }
}

function hostState() {
    return (globalThis.overtakeParked ? 1 : 0) + ',' + keyId;
}

function sendKeyNow() {
    lastHostState = hostState();
    lastHostStateAt = Date.now();
    send('host_state', lastHostState);
}

/* The heartbeat. Returns true if it used this tick's write. */
function refreshHostState() {
    const state = hostState();
    const now = Date.now();
    if (state === lastHostState && now - lastHostStateAt < HOST_STATE_REFRESH_MS) return false;
    lastHostState = state;
    lastHostStateAt = now;
    host_module_set_param('host_state', state);
    return true;
}

/* ---- push to talk --------------------------------------------------------- */

function wantsKey() {
    return latched.play || latched.pad || held.play || Object.keys(held.pads).length > 0;
}

function updateKey() {
    if (wantsKey() && !keyId) {
        nextKeyId = nextKeyId >= 0x3fffffff ? 1 : nextKeyId + 1;
        keyId = nextKeyId;
        sendKeyNow();
    } else if (!wantsKey() && keyId) {
        keyId = 0;
        sendKeyNow();
    }
    needsRedraw = true;
}

function releaseAll() {
    latched = { play: false, pad: false };
    held = { play: false, pads: {} };
    updateKey();
}

function pttPress(source, note) {
    const modes = source === 'play' ? PLAY_MODES : PAD_MODES;
    const mode = modes[source === 'play' ? settings.play : settings.pad];
    if (mode === 'Off') return;
    if (mode === 'Latching' && latched[source]) {
        latched[source] = false;
        updateKey();
        return;
    }
    if (!num('ready')) {
        sayNav(num('link') === LINK_IDLE ? 'Not connected' : 'Not connected yet');
        return;
    }
    if (mode === 'Latching') latched[source] = true;
    else if (source === 'play') held.play = true;
    else held.pads[note] = true;
    updateKey();
}

function pttRelease(source, note) {
    if (source === 'play') held.play = false;
    else delete held.pads[note];
    updateKey();
}

/* ---- connection ----------------------------------------------------------- */

function connect() {
    if (!settings.node) {
        sayNav('No node set. Add favorites in Schwung Manager');
        return;
    }
    releaseAll();
    send('connect', settings.node);
}

function disconnect() {
    releaseAll();
    if (num('link') === LINK_IDLE) {
        sayNav('Not connected');
        return;
    }
    send('disconnect', 1);
}

/* ---- settings and favorites ----------------------------------------------- */

function readJson(path) {
    try {
        const v = JSON.parse(host_read_file(path) || '{}');
        return v && typeof v === 'object' ? v : {};
    } catch (e) {
        console.log('movestar: cannot read ' + path + ': ' + e);
        return {};
    }
}

/* One "node | label" per line; the label is optional. */
function parseFavorites(text) {
    const out = [];
    String(text || '').split('\n').forEach((line) => {
        const m = /^\s*([1-9]\d{3,6})(?:\s*\|?\s*(.*?))?\s*$/.exec(line);
        if (m && !out.some((f) => f.node === m[1])) out.push({ node: m[1], label: m[2] || '' });
    });
    return out;
}

function loadSettings() {
    favorites = parseFavorites(readJson(CONFIG_PATH).favorites);
    const stored = readJson(SETTINGS_PATH);
    const whole = (v, max, fallback) =>
        Number.isInteger(v) && v >= 0 && v <= max ? v : fallback;
    settings = {
        node: /^[1-9]\d{3,6}$/.test(stored.node) ? stored.node : '',
        play: whole(stored.play, 2, 0),
        pad: whole(stored.pad, 2, 0),
        duck: whole(stored.duck, 1, 1)
    };
    if (!settings.node && favorites.length) settings.node = favorites[0].node;
}

function saveSettings() {
    host_ensure_dir(STATE_DIR);
    if (!host_write_file(SETTINGS_PATH, JSON.stringify(settings))) {
        console.log('movestar: could not save settings');
    }
}

function nextNode() {
    favorites = parseFavorites(readJson(CONFIG_PATH).favorites);
    const nodes = favorites.map((f) => f.node);
    if (settings.node && nodes.indexOf(settings.node) < 0) nodes.push(settings.node);
    if (!nodes.length) return;
    settings.node = nodes[(nodes.indexOf(settings.node) + 1) % nodes.length];
    saveSettings();
}

/* ---- status --------------------------------------------------------------- */

function statusText() {
    if (num('tx') === TX_ON) {
        const s = num('txs');
        return 'TX ' + Math.floor(s / 60) + ':' + String(s % 60).padStart(2, '0');
    }
    if (num('tx') !== TX_IDLE) return 'Keying';
    if (num('rx')) return 'Receiving';
    if (num('ready')) return 'Connected';
    return ['Idle', 'Logging in', 'Calling', 'Checking', 'Joining'][num('link')] || 'Idle';
}

function pollStatus() {
    const raw = host_module_get_param('status');
    if (!raw) return;
    const next = {};
    String(raw).split(';').forEach((pair) => {
        const eq = pair.indexOf('=');
        if (eq > 0) next[pair.slice(0, eq)] = pair.slice(eq + 1);
    });
    status = next;
    needsRedraw = true;

    if (duckPending) {
        if (num('duck') === settings.duck) duckPending = false;
        else send('duck', settings.duck);
    }
    if (!seen) {
        seen = { ev: num('ev'), ready: num('ready'), rel: num('rel') };
        return;
    }
    if (num('rel') !== seen.rel) {
        /* The DSP stopped transmitting on its own: forget the latches too. */
        seen.rel = num('rel');
        releaseAll();
        if (num('why') === WHY_TIMEOUT) say('Transmit time out');
        else if (num('why') === WHY_STALLED) say('Transmit released');
    }
    if (num('ev') !== seen.ev) {
        seen.ev = num('ev');
        if (num('link') === LINK_IDLE) {
            releaseAll();
            say(status.msg || 'Disconnected');
        } else if (num('link') === LINK_PREPARING) {
            say('Connecting to ' + speakNode(status.node));
        }
    }
    if (num('ready') !== seen.ready) {
        seen.ready = num('ready');
        if (seen.ready) say('Connected to ' + speakNode(status.node));
    }
}

/* ---- screen, speech and LEDs ---------------------------------------------- */

const ITEMS = [
    {
        label: () => 'Status',
        value: () => statusText(),
        spoken: () => statusText() + (num('link') === LINK_IDLE || !status.node
            ? '' : ', ' + speakNode(status.node)),
        click: () => {}
    },
    {
        label: () => 'Node',
        value: () => settings.node || 'None',
        spoken: () => settings.node ? speakDigits(settings.node) +
            (labelFor(settings.node) ? ', ' + labelFor(settings.node) : '')
            : 'none. Add favorites in Schwung Manager',
        click: () => nextNode()
    },
    {
        label: () => num('link') === LINK_IDLE ? 'Connect' : 'Disconnect',
        value: () => '',
        click: () => num('link') === LINK_IDLE ? connect() : disconnect(),
        silent: true
    },
    {
        label: () => 'Play PTT',
        value: () => PLAY_MODES[settings.play],
        click: () => {
            releaseAll();
            settings.play = (settings.play + 1) % PLAY_MODES.length;
            saveSettings();
        }
    },
    {
        label: () => 'Pad PTT',
        value: () => PAD_MODES[settings.pad],
        click: () => {
            releaseAll();
            settings.pad = (settings.pad + 1) % PAD_MODES.length;
            saveSettings();
        }
    },
    {
        label: () => 'Bkgd duck',
        spokenLabel: 'Background duck',
        value: () => settings.duck ? '-12 dB' : '0 dB',
        spoken: () => settings.duck ? 'minus 12 decibels' : '0 decibels',
        click: () => {
            settings.duck = settings.duck ? 0 : 1;
            duckPending = true;
            send('duck', settings.duck);
            saveSettings();
        }
    },
    {
        label: () => 'Background',
        spokenLabel: 'Run in background',
        value: () => '',
        click: () => park(),
        silent: true
    }
];

function describe(item) {
    const value = (item.spoken || item.value)();
    const label = item.spokenLabel || item.label();
    return value ? label + ': ' + value : label;
}

function park() {
    if (typeof host_suspend_overtake !== 'function') {
        sayNav('Background is not available on this version of Schwung');
        return;
    }
    releaseAll();
    speakNow('Movestar in background');
    host_suspend_overtake();
}

function updateLeds(force) {
    const tx = num('tx') !== TX_IDLE;
    const ready = !!num('ready');
    const pad = tx ? Red : num('rx') ? Green : ready ? DarkGrey : Black;
    PTT_PADS.forEach((note) => setLED(note, pad, force));
    setButtonLED(MovePlay, tx ? WhiteLedBright : ready ? WhiteLedDim : WhiteLedOff, force);
    setButtonLED(MoveDelete, num('link') !== LINK_IDLE ? WhiteLedDim : WhiteLedOff, force);
}

function draw() {
    clear_screen();
    drawMenuHeader('Movestar', num('tx') !== TX_IDLE ? 'TX' : num('rx') ? 'RX' : '');
    drawMenuList({
        items: ITEMS,
        selectedIndex: selected,
        getLabel: (item) => item.label(),
        getValue: (item) => item.value(),
        valueAlignRight: true,
        prioritizeSelectedValue: true,
        announce: false
    });
    drawMenuFooter(['Del: disc', 'Back: bkgd']);
    host_flush_display();
    needsRedraw = false;
}

/* ---- host callbacks ------------------------------------------------------- */

globalThis.init = function () {
    selected = 0;
    status = {};
    seen = null;
    waiting = [];
    latched = { play: false, pad: false };
    held = { play: false, pads: {} };
    keyId = 0;
    nextKeyId = (Date.now() % 0x3ffffff0) + 1;
    lastHostState = '';
    loadSettings();
    duckPending = true; /* the DSP may still be loading */
    needsRedraw = true;
    refreshHostState();
    updateLeds(true);
    speakNow('Movestar. ' + (settings.node ? speakNode(settings.node)
        : 'No node set. Add favorites in Schwung Manager'));
};

globalThis.onResume = function () {
    favorites = parseFavorites(readJson(CONFIG_PATH).favorites);
    lastHostState = '';
    needsRedraw = true;
    updateLeds(true);
    sayNav('Movestar resumed. ' + describe(ITEMS[0]));
};

globalThis.tick = function () {
    /* The controls are out of reach in the background: never stay keyed. */
    if (globalThis.overtakeParked && wantsKey()) {
        releaseAll();
        return;
    }

    /* At most one param write per tick. */
    refreshHostState();

    const now = Date.now();
    if (now - lastPollAt >= STATUS_POLL_MS) {
        lastPollAt = now;
        pollStatus();
    }
    if (waiting.length && !onAir()) speakNow(waiting.splice(0).join('. '));
    if (!globalThis.overtakeParked) {
        updateLeds(false);
        if (needsRedraw) draw();
    }
};

globalThis.onMidiMessageInternal = function (data) {
    if (!data) return;
    const type = data[0] & 0xF0;

    if (type === 0x90 || type === 0x80) {
        const note = data[1];
        if (PTT_PADS.indexOf(note) < 0) return;
        if (type === 0x90 && data[2] > 0) pttPress('pad', note);
        else pttRelease('pad', note);
        return;
    }
    if (type !== 0xB0) return;
    const cc = data[1];
    const value = data[2];

    if (cc === MovePlay) {
        if (value > 0) pttPress('play');
        else pttRelease('play');
    } else if (cc === MoveDelete) {
        if (value > 0) disconnect();
    } else if (cc === MoveMainKnob) {
        const delta = decodeDelta(value);
        if (!delta) return;
        const next = Math.max(0, Math.min(ITEMS.length - 1, selected + (delta > 0 ? 1 : -1)));
        if (next !== selected) {
            selected = next;
            sayNav(describe(ITEMS[selected]));
            needsRedraw = true;
        }
    } else if (cc === MoveMainButton && value > 0) {
        const item = ITEMS[selected];
        item.click();
        if (!item.silent) sayNav(describe(item));
        needsRedraw = true;
    } else if (cc === MoveBack && value > 0) {
        park(); /* Shift+Back is taken by the host: full exit. */
    }
};

globalThis.onMidiMessageExternal = function () {};
