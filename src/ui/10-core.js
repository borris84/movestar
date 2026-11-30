/*
 * Movestar: on-device UI.
 *
 * dsp.so owns the connection and decides what is actually on the air; this file
 * says what the user wants and shows and speaks what is happening.
 *
 * The host keeps calling tick() after the tool is parked in the background and
 * sets globalThis.overtakeParked while it does (drawing calls are no-ops then).
 *
 * The files in src/ui are joined in name order into one ui.js when building.
 * Schwung reloads ui.js on every launch but would keep serving stale copies of
 * modules it imported.
 */

import { MoveBack, MoveMainButton, MoveMainKnob, MovePlay, MoveDelete, MoveShift, MovePad1,
    MoveRow1, MoveRow2, MoveRow3, MoveRow4, MoveCopy, MoveLeft, MoveRight, MoveStep1,
    MoveUndo, MoveMute, MoveSample, MoveUp, MoveDown, MoveKnob1, MoveRec, MoveCapture, MoveLoop,
    Black, DarkGrey, LightGrey, White, Red, Green, Blue, Purple, AzureBlue,
    WhiteLedOff, WhiteLedDim, WhiteLedBright }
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
const PASSWORD_PATH = MODULE_DIR + '/secrets/password.txt';
const RECENTS_PATH = STATE_DIR + '/recents.json';
const DIRECTORY_PATH = STATE_DIR + '/nodedb.txt';
const STATS_PATH = STATE_DIR + '/stats.json';
const DEBUG_LOG_FLAG = '/data/UserData/schwung/debug_log_on';

const PTT_PADS = [0, 1, 2, 3, 4, 5, 6, 7].map((i) => MovePad1 + i); /* bottom row */
const HOST_STATE_REFRESH_MS = 200; /* the DSP unkeys if it hears nothing for 1.5 s */
const STATUS_POLL_MS = 100;
const BOOK_REFRESH_MS = 1000; /* Schwung Manager may change config.json */

/* Values of status.link and status.tx */
const LINK_IDLE = 0, LINK_PREPARING = 1, LINK_UP = 4;
const TX_IDLE = 0, TX_ON = 3;
/* status.why: reasons the DSP ended a transmission by itself */
const WHY_STALLED = 3, WHY_TIMEOUT = 4;

const PLAY_MODES = ['Latching', 'Momentary', 'Off'];
const PAD_MODES = ['Momentary', 'Latching', 'Off'];
const KEY_SOUNDS = ['Blip', 'Click', 'Off'];
const END_SOUNDS = ['Beep', 'Chirp', 'Off'];
const LEVELS = [-30, -25, -20, -15, -10]; /* dB */
const TIME_LIMITS = [30, 60, 90, 120, 180]; /* longest transmission, seconds */

/* In default priority order. "spoken" avoids the speech engine mangling names. */
const CODECS = {
    slin16: { label: 'SLIN16', spoken: 'S lin 16' },
    g722: { label: 'G.722', spoken: 'G 7 22' },
    opus: { label: 'Opus', spoken: 'Opus' },
    ulaw: { label: 'mu-law', spoken: 'mu law' },
    adpcm: { label: 'ADPCM', spoken: 'A D P C M' },
    gsm: { label: 'GSM', spoken: 'G S M' }
};
const DEFAULT_ORDER = Object.keys(CODECS);
/* Few nodes take these, so they start off and mu-law is asked for first. */
const DEFAULT_OFF = ['slin16', 'g722', 'opus'];

let shiftHeld = false;
let status = {};
let settings = {};
let needsRedraw = true;
/* Settings the DSP needs, by revision; resent until it reports the same one. */
let configRevision = 1;

/* What the user is doing with the PTT controls. */
let latched = { play: false, pad: false };
let held = { play: false, pads: {} };
let keyId = 0;          /* 0 = not keyed; each new press gets a new number */
let nextKeyId = 1;

let lastHostState = '';
let lastHostStateAt = 0;
let lastPollAt = 0;
let lastBookAt = 0;
let seen = null;        /* last status values acted upon */
let waiting = [];       /* announcements held back while transmitting */

/* "506316" -> "5 0 6 3 1 6", so node numbers are never read as whole numbers. */
function speakDigits(text) {
    return String(text).split('').join(' ');
}

/* A call sign goes to the speech engine as one word in capitals, which it reads
 * far better than separate letters. Node numbers are the opposite: digit by
 * digit (speakDigits). The pattern is a prefix, a number and a suffix, with an
 * optional "/P" or "-P". */
const CALL_SIGN =
    /^([A-Z]{1,2}|[0-9][A-Z]|[A-Z][0-9])[0-9]{1,4}[A-Z]{1,4}([\/-][A-Z0-9]{1,4})?$/i;

/* Capitalise any call signs among the words of a text. */
function speakCalls(text) {
    return String(text).split(' ')
        .map((word) => CALL_SIGN.test(word) ? word.toUpperCase() : word).join(' ');
}

function labelFor(node) {
    const f = favorites.filter((x) => x.node === node)[0];
    return f ? f.label : '';
}

function callOf(node) {
    const found = directoryFind(node);
    return found ? found.call : '';
}

/* For the screen: "506316 N0CALL". */
function nodeText(node) {
    const call = callOf(node);
    return call ? node + ' ' + call : node;
}

/* For speech: digits one by one, then the call sign and the favorite's name. */
function speakNode(node) {
    const parts = ['node ' + speakDigits(node)];
    const call = callOf(node);
    if (call) parts.push(speakCalls(call));
    const label = labelFor(node);
    if (label && label.toUpperCase() !== call.toUpperCase()) parts.push(speakCalls(label));
    return parts.join(', ');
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

/* The speech engine drops what it is saying when told something new, and does
 * not say when it has finished, so the length of a message is estimated. */
const SPEECH_START_MS = 500, SPEECH_MS_PER_CHARACTER = 75;
let speechUntil = 0;

function speakNow(text) {
    speechUntil = Date.now() + SPEECH_START_MS + text.length * SPEECH_MS_PER_CHARACTER;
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

/* Every write starts with this launch's code, or the DSP ignores it. Until the
 * DSP is there to give it, writes go without and are repeated later. */
let session = '';

function sealed(value) {
    if (!session) {
        const code = String(host_module_get_param('session') || '');
        if (/^[0-9a-f]{32}$/.test(code)) session = code;
    }
    return session + ' ' + value;
}

/* A plain write can be dropped while the tool is in the foreground, so anything
 * the user did is sent in the blocking form. */
function send(key, value) {
    if (typeof host_module_set_param_blocking === 'function') {
        host_module_set_param_blocking(key, sealed(value), 200);
    } else {
        host_module_set_param(key, sealed(value));
    }
}

/* Anything but a clear "no" counts as the built-in speaker. */
function speakerInUse() {
    return typeof host_speaker_active === 'function' ? !!host_speaker_active() : true;
}

function hostState() {
    return (globalThis.overtakeParked ? 1 : 0) + ',' + keyId + ',' + (speakerInUse() ? 1 : 0);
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
    host_module_set_param('host_state', sealed(state));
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
        sayNav('No node set. Choose Quick connect');
        return;
    }
    releaseAll();
    cancelRetry();
    send('connect', settings.node);
}

function connectTo(node) {
    settings.node = node;
    saveSettings();
    goHomeQuiet();
    connect();
}

function disconnect() {
    releaseAll();
    const waiting = retryPending();
    cancelRetry();
    if (num('link') === LINK_IDLE) {
        sayNav(waiting ? 'Reconnect cancelled' : 'Not connected');
        needsRedraw = true;
        return;
    }
    send('disconnect', 1);
}

/* ---- settings ------------------------------------------------------------- */

function readJson(path) {
    try {
        const v = JSON.parse(host_read_file(path) || '{}');
        return v && typeof v === 'object' ? v : {};
    } catch (e) {
        console.log('movestar: cannot read ' + path + ': ' + e);
        return {};
    }
}

function loadSettings() {
    const stored = readJson(SETTINGS_PATH);
    const whole = (v, max, fallback) =>
        Number.isInteger(v) && v >= 0 && v <= max ? v : fallback;
    /* every codec exactly once, in the saved order, new ones at the end */
    const order = (Array.isArray(stored.codecs) ? stored.codecs : [])
        .filter((c, i, all) => DEFAULT_ORDER.indexOf(c) >= 0 && all.indexOf(c) === i);
    DEFAULT_ORDER.forEach((c) => { if (order.indexOf(c) < 0) order.push(c); });
    let off = (Array.isArray(stored.off) ? stored.off : DEFAULT_OFF)
        .filter((c) => DEFAULT_ORDER.indexOf(c) >= 0);
    if (order.every((c) => off.indexOf(c) >= 0)) off = DEFAULT_OFF.slice();
    settings = {
        node: /^[1-9]\d{3,6}$/.test(stored.node) ? stored.node : '',
        play: whole(stored.play, 2, 0),
        pad: whole(stored.pad, 2, 0),
        audio: loadAudio(stored),
        rec: loadRecording(stored),
        codecs: order,
        off: off,
        keySound: whole(stored.keySound, 2, 0),
        keyLevel: whole(stored.keyLevel, LEVELS.length - 1, 2),
        endSound: whole(stored.endSound, 2, 0),
        endLevel: whole(stored.endLevel, LEVELS.length - 1, 2),
        limit: whole(stored.limit, TIME_LIMITS.length - 1, TIME_LIMITS.length - 1),
        reconnect: whole(stored.reconnect, 1, 0),
        announce: whole(stored.announce, 1, 0),
        parkTold: whole(stored.parkTold, 1, 0), /* the background warning was given */
        /* when the node directory was last checked */
        dbChecked: whole(stored.dbChecked, Number.MAX_SAFE_INTEGER, 0)
    };
    if (!settings.node && favorites.length) settings.node = favorites[0].node;
}

function enabled(codec) {
    return settings.off.indexOf(codec) < 0;
}

function configString() {
    return [configRevision, settings.audio.duck + ',' + settings.audio.volume,
        [settings.keySound, LEVELS[settings.keyLevel], settings.endSound,
            LEVELS[settings.endLevel]].join(','),
        settings.codecs.filter(enabled).join(','), TIME_LIMITS[settings.limit]].join('|');
}

/* The user changed something the DSP uses. */
function reconfigure() {
    configRevision++;
    send('config', configString());
    saveSettings();
}

function saveSettings() {
    host_ensure_dir(STATE_DIR);
    if (!host_write_file(SETTINGS_PATH, JSON.stringify(settings))) {
        console.log('movestar: could not save settings');
    }
}

/* What the home screen's Node can be set to: the favorites, then the current
 * node if it is not one of them. */
function nodeChoices() {
    refreshBook();
    const nodes = favorites.map((f) => f.node);
    if (settings.node && nodes.indexOf(settings.node) < 0) nodes.push(settings.node);
    return nodes;
}

/* ---- status --------------------------------------------------------------- */

function codecName(key, spoken) {
    const c = CODECS[key];
    return c ? (spoken ? c.spoken : c.label) : '';
}

function statusText() {
    if (num('tx') === TX_ON) {
        const s = num('txs');
        return 'TX ' + Math.floor(s / 60) + ':' + String(s % 60).padStart(2, '0');
    }
    if (num('tx') !== TX_IDLE) return 'Keying';
    if (num('rx')) return 'Receiving';
    if (num('ready')) return 'Connected';
    if (num('link') === LINK_IDLE && retryPending()) return 'Retry in ' + retrySeconds() + ' s';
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

    /* the DSP may still be loading, or a write may have been lost */
    if (num('cfg') !== configRevision) send('config', configString());
    else autoUpdateDirectory();
    syncAudio();
    syncRecording();
    pollRecording();
    checkRequests();
    pollLink();
    pollMessage();
    if (!seen) {
        seen = { ev: num('ev'), ready: num('ready'), rel: num('rel'), link: num('link') };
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
            callEnded(status.msg || 'Disconnected');
        } else if (num('link') === LINK_PREPARING &&
            (seen.link === LINK_IDLE || status.node !== seen.node) && !retryPending()) {
            /* not again when the node refuses a codec and the next is tried */
            say('Connecting to ' + speakNode(status.node));
        }
        seen.node = status.node;
    }
    seen.link = num('link');
    if (num('ready') !== seen.ready) {
        seen.ready = num('ready');
        if (seen.ready) {
            callStarted(status.node);
            addRecent(status.node);
            say('Connected to ' + speakNode(status.node) + ', ' +
                codecName(status.codec, true) + (muted ? ', muted' : ''));
        }
    }
}
