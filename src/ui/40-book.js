/* ---- requests to the DSP's file worker ------------------------------------ */

/* Values of the request results in status (see store.h) */
const STORE_OK = 1, STORE_UNCHANGED = 2, STORE_NOT_FOUND = 3, STORE_LIMITED = 4,
    STORE_FAILED = 6;
const REQUESTS = {
    config: { param: 'save_config', id: 'cfs', result: 'cfr', write: true, timeout: 10000 },
    password: { param: 'save_password', id: 'pws', result: 'pwr', write: true, timeout: 10000 },
    directory: { param: 'dir_update', id: 'dbs', result: 'dbr', write: false, timeout: 150000 },
    stats: { param: 'dir_stats', id: 'sts', result: 'str', write: false, timeout: 30000 }
};
const RESEND_MS = 1000;

let pending = {};   /* kind -> the request waiting for its result */
let requestId = 0;

function request(kind, arg, done) {
    requestId = requestId >= 0x3fffffff ? 1 : requestId + 1;
    const now = Date.now();
    pending[kind] = { id: requestId, arg: arg, done: done, since: now, sentAt: now };
    send(REQUESTS[kind].param, requestId + '|' + arg);
}

function checkRequests() {
    Object.keys(pending).forEach((kind) => {
        const p = pending[kind];
        const r = REQUESTS[kind];
        const now = Date.now();
        if (num(r.id) === p.id) {
            delete pending[kind];
            p.done(num(r.result));
        } else if (now - p.since > r.timeout) {
            delete pending[kind];
            p.done(STORE_FAILED);
        } else if (r.write && now - p.sentAt > RESEND_MS) {
            /* saving twice does no harm; a lost save would */
            p.sentAt = now;
            send(r.param, p.id + '|' + p.arg);
        }
    });
}

/* ---- config.json: account, favorites, step buttons ------------------------ */

const CONFIG_MAX = 16000;
const FAVORITE_LINE = /^\s*([1-9]\d{3,6})(?:\s*\|?\s*(.*?))?\s*$/;
const STEP_COUNT = 16;

let config = {};
let configText = '';
let configBad = false;
let favorites = [];
let speedDials = {}; /* step button 1-16 -> node */

/* One "node | label" per line; the label is optional. */
function parseFavorites(text) {
    const out = [];
    String(text || '').split('\n').forEach((line) => {
        const m = FAVORITE_LINE.exec(line);
        if (m && !out.some((f) => f.node === m[1])) out.push({ node: m[1], label: m[2] || '' });
    });
    return out;
}

/* "1=506316,3=55553" */
function parseSteps(text) {
    const out = {};
    String(text || '').split(',').forEach((part) => {
        const m = /^\s*(\d{1,2})\s*=\s*([1-9]\d{3,6})\s*$/.exec(part);
        if (m && Number(m[1]) >= 1 && Number(m[1]) <= STEP_COUNT) out[Number(m[1])] = m[2];
    });
    return out;
}

/* null if the file is there but cannot be understood */
function readConfig() {
    const text = host_read_file(CONFIG_PATH);
    if (!text || !String(text).trim()) return {};
    try {
        const v = JSON.parse(text);
        return v && typeof v === 'object' && !Array.isArray(v) ? v : null;
    } catch (e) {
        return null;
    }
}

function useConfig(next) {
    config = next;
    favorites = parseFavorites(next.favorites);
    speedDials = parseSteps(next.speed_dials);
    needsRedraw = true;
}

function refreshBook() {
    if (pending.config) return; /* ours is newer than the file */
    const next = readConfig();
    configBad = next === null;
    if (!next) return;
    const text = JSON.stringify(next);
    if (text !== configText) {
        configText = text;
        useConfig(next);
    }
}

/* Change some settings, keeping whatever else the file holds. */
function saveConfig(changes, success) {
    refreshBook();
    if (configBad) {
        say('The settings file is damaged. Not saved');
        return false;
    }
    const next = Object.assign({}, config, changes);
    const body = JSON.stringify(next, null, 2) + '\n';
    if (body.length > CONFIG_MAX) {
        say('The settings file is full. Not saved');
        return false;
    }
    useConfig(next);
    configText = '';
    request('config', body, (result) => {
        if (result !== STORE_OK) say('Could not save settings');
        else if (success) say(success);
    });
    return true;
}

function isFavorite(node) {
    return favorites.some((f) => f.node === node);
}

function favoriteLines() {
    return String(config.favorites || '').split('\n');
}

function lineNode(line) {
    const m = FAVORITE_LINE.exec(line);
    return m ? m[1] : '';
}

function favoriteLine(node, label) {
    const clean = String(label || '').replace(/[|\r\n]/g, ' ').trim();
    return clean ? node + ' | ' + clean : node;
}

/* Lines we do not understand stay where they are. */
function saveFavorites(lines, success) {
    while (lines.length && !lines[lines.length - 1].trim()) lines.pop();
    return saveConfig({ favorites: lines.join('\n') }, success);
}

function addFavorite(node) {
    refreshBook();
    if (isFavorite(node)) {
        sayNav('Already a favorite');
        return;
    }
    saveFavorites(favoriteLines().concat([node]), 'Added ' + speakNode(node) + ' to favorites');
}

function removeFavorite(node) {
    saveFavorites(favoriteLines().filter((line) => lineNode(line) !== node),
        'Removed from favorites');
}

function renameFavorite(node, label) {
    saveFavorites(favoriteLines().map((line) =>
        lineNode(line) === node ? favoriteLine(node, label) : line), 'Name saved');
}

/* Returns the favorite's new place in the list. */
function moveFavorite(index, step) {
    const to = index + step;
    if (to < 0 || to >= favorites.length) return index;
    const lines = favoriteLines();
    const at = (i) => lines.findIndex((line) => lineNode(line) === favorites[i].node);
    const a = at(index);
    const b = at(to);
    const moved = lines[a];
    lines[a] = lines[b];
    lines[b] = moved;
    return saveFavorites(lines) ? to : index;
}

function stepsOf(node) {
    return Object.keys(speedDials).filter((slot) => speedDials[slot] === node).map(Number);
}

function setStep(slot, node) {
    const next = Object.assign({}, speedDials);
    if (node) next[slot] = node;
    else delete next[slot];
    return saveConfig({
        speed_dials: Object.keys(next).map((k) => k + '=' + next[k]).join(',')
    }, node ? 'Step ' + slot + ' saved, ' + speakNode(node) : 'Step ' + slot + ' cleared');
}

/* Press: connect. Shift and press: save a node there, or clear it. */
function stepPress(slot, shift) {
    refreshBook();
    const stored = speedDials[slot];
    if (shift) {
        const node = contextNode();
        if (!node) sayNav('No node to save');
        else setStep(slot, stored === node ? '' : node);
    } else if (!stored) {
        sayNav('Step ' + slot + ' is empty. Hold Shift and press it to save a node');
    } else if (num('link') !== LINK_IDLE && status.node === stored) {
        sayNav('Already connected to ' + speakNode(stored));
    } else {
        connectTo(stored);
    }
}

/* ---- recent nodes --------------------------------------------------------- */

const RECENT_MAX = 20;
let recents = [];

function loadRecents() {
    const list = readJson(RECENTS_PATH).list;
    recents = (Array.isArray(list) ? list : [])
        .filter((r) => r && /^[1-9]\d{3,6}$/.test(r.node) && Number.isFinite(r.t))
        .slice(0, RECENT_MAX);
}

function addRecent(node) {
    if (!node) return;
    recents = [{ node: node, t: Date.now() }]
        .concat(recents.filter((r) => r.node !== node)).slice(0, RECENT_MAX);
    host_ensure_dir(STATE_DIR);
    if (!host_write_file(RECENTS_PATH, JSON.stringify({ list: recents }))) {
        console.log('movestar: could not save recent nodes');
    }
}

/* How long ago, for the screen and for speech. */
function ago(t) {
    const minutes = Math.max(0, Math.floor((Date.now() - t) / 60000));
    if (minutes < 1) return { short: 'now', spoken: 'just now' };
    const [n, short, word] = minutes < 60 ? [minutes, 'm', 'minute']
        : minutes < 1440 ? [Math.floor(minutes / 60), 'h', 'hour']
            : [Math.floor(minutes / 1440), 'd', 'day'];
    return { short: n + short, spoken: n + ' ' + word + (n === 1 ? '' : 's') + ' ago' };
}

/* ---- the node directory and live node status ------------------------------ */

const DIRECTORY_AGE_MS = 24 * 3600 * 1000;
const STATS_AGE_MS = 60000; /* the status server limits how often we may ask */
const STATS_TEXT = {
    checking: ['Checking', 'being checked'], yes: ['Yes', 'allowed'],
    no: ['No', 'not accepted'], unlisted: ['No status', 'unknown, no status for this node'],
    busy: ['Busy', 'unknown, the server is busy'], unknown: ['Unknown', 'unknown']
};

let autoChecked = false;
let later = null; /* {text, when()}: news to add once speech has finished */
let nodeStats = {}; /* node -> {state, at} */

function loadDirectory() {
    directorySet(host_read_file(DIRECTORY_PATH));
    needsRedraw = true;
}

function requestDirectory(spoken) {
    if (pending.directory) {
        if (spoken) {
            pending.directory.spoken = true;
            sayNav('The directory is downloading');
        }
        return;
    }
    request('directory', '', (result) => {
        const asked = mine.spoken;
        if (result === STORE_OK || result === STORE_UNCHANGED) {
            settings.dbChecked = Date.now();
            saveSettings();
        }
        if (result === STORE_OK || !directory.text) loadDirectory();
        if (!asked) return;
        if (result === STORE_OK) say('Directory updated, ' + directory.count + ' nodes');
        else if (result === STORE_UNCHANGED) say('The directory is up to date');
        else say('The directory download failed');
    });
    const mine = pending.directory;
    mine.spoken = spoken;
    if (spoken) sayNav('Downloading the node directory');
}

/* Once per launch, when the DSP is known to be listening. */
function autoUpdateDirectory() {
    if (autoChecked) return;
    autoChecked = true;
    if (!directory.text || Date.now() - settings.dbChecked > DIRECTORY_AGE_MS) {
        requestDirectory(false);
    }
}

function statsState(node) {
    return nodeStats[node] ? nodeStats[node].state : 'unknown';
}

function statsFrom(node, result) {
    if (result === STORE_NOT_FOUND) return 'unlisted';
    if (result === STORE_LIMITED) return 'busy';
    if (result !== STORE_OK) return 'unknown';
    const reply = readJson(STATS_PATH);
    const info = reply.node || (reply.stats && reply.stats.user_node);
    if (!info || String(info.name) !== node) return 'unknown';
    const access = String(info.access_webtransceiver);
    return access === '1' ? 'yes' : access === '0' ? 'no' : 'unknown';
}

/* Ask whether a node accepts logins from apps. */
function checkNode(node, again) {
    const known = nodeStats[node];
    if (pending.stats && pending.stats.node === node) return;
    if (!again && known && known.state !== 'unknown' && Date.now() - known.at < STATS_AGE_MS) {
        return;
    }
    if (pending.stats) delete nodeStats[pending.stats.node];
    nodeStats[node] = { state: 'checking', at: Date.now() };
    request('stats', node, (result) => {
        nodeStats[node] = { state: statsFrom(node, result), at: Date.now() };
        needsRedraw = true;
        later = {
            text: 'App logins ' + STATS_TEXT[statsState(node)][1],
            when: () => cardNode() === node
        };
    });
    pending.stats.node = node;
}

/* Said only if the user is still where it matters. */
function sayLater() {
    if (!later || Date.now() < speechUntil || onAir()) return;
    if (later.when() && !entry) speakNow(later.text);
    later = null;
}
