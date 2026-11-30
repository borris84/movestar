/* ---- what the connected node tells us ------------------------------------- */

/* Values of status.wr (see engine.h) */
const WHO_DONE = 1, WHO_TOO_SOON = 2, WHO_NOT_CONNECTED = 3;
const WHO_TIMEOUT_MS = 6000;
const TALKER_FRESH_MS = 30000;
/* link list modes: [screen, speech] */
const LINK_MODES = {
    T: ['', ''], R: ['Mon', 'monitor only'], C: ['...', 'connecting'], L: ['Loc', 'local monitor']
};
const DTMF_NAMES = { '*': 'star', '#': 'pound' };
const DTMF_ORDER = '1234567890*#ABCD'.split('');
/* a telephone keypad on the left-hand pads */
const DTMF_PADS = {
    92: '1', 93: '2', 94: '3', 95: 'A', 84: '4', 85: '5', 86: '6', 87: 'B',
    76: '7', 77: '8', 78: '9', 79: 'C', 68: '*', 69: '0', 70: '#', 71: 'D'
};

let links = [];       /* [{mode, name}]: what is linked to the connected node */
let linksCut = false; /* the node shortened its list */
let linksSeen = -1;
let talkers = null;   /* {at, list: [{node, keyed, seconds}]} */
let whoId = 0;
let whoWaiting = null; /* {done, since} */
let muted = false;
let figures = {};     /* the statistics, while they are on screen */
let dtmfSent = '';

function resetLinkState() {
    links = [];
    linksCut = false;
    linksSeen = -1;
    talkers = null;
    whoId = Date.now() % 1000000000;
    whoWaiting = null;
    muted = false;
    figures = {};
    dtmfSent = '';
}

/* "T2000,R2001,TW1AW" -> entries; "R000000" says the list was cut short. */
function parseLinks(text) {
    const list = [];
    const names = {};
    let cut = false;
    String(text).split(',').forEach((part) => {
        const m = /^([TRCL])([A-Za-z0-9\/-]{1,15})$/.exec(part.trim());
        if (!m) return;
        if (m[2] === '000000') cut = true;
        else if (!names[m[2]]) {
            names[m[2]] = true;
            list.push({ mode: m[1], name: m[2] });
        }
    });
    return { list: list, cut: cut };
}

function readLinks() {
    if (num('ls') === linksSeen) return;
    const raw = host_module_get_param('links');
    if (!raw) return; /* it was changing: next time */
    const bar = String(raw).indexOf('|');
    if (bar < 0) return;
    /* keep the cursor on the same node while the list changes under it */
    const key = frame().view.keepsPlace ? selectedItem().key : null;
    const next = parseLinks(String(raw).slice(bar + 1));
    links = next.list;
    linksCut = next.cut;
    linksSeen = Number(String(raw).slice(0, bar));
    noteLinks(next);
    if (key) {
        const at = items().findIndex((i) => i.key === key);
        if (at >= 0) frame().selected = at;
    }
    needsRedraw = true;
}

/* Ask who is transmitting; done(result) when the answers are in. */
function askWho(done) {
    if (!num('ready')) {
        done(WHO_NOT_CONNECTED);
        return;
    }
    whoId = whoId >= 0x3fffffff ? 1 : whoId + 1;
    whoWaiting = { done: done, since: Date.now() };
    send('who', whoId);
}

function readWho() {
    if (!whoWaiting) return;
    if (num('wq') !== whoId) {
        if (Date.now() - whoWaiting.since > WHO_TIMEOUT_MS) whoWaiting = null;
        return;
    }
    const result = num('wr');
    const done = whoWaiting.done;
    if (result === WHO_DONE) {
        const raw = String(host_module_get_param('who') || '');
        talkers = {
            at: Date.now(),
            list: raw.split(';').map((part) => part.split(',')).filter((f) => f.length === 3)
                .map((f) => ({ node: f[0], keyed: f[1] === '1', seconds: Number(f[2]) }))
        };
    }
    whoWaiting = null;
    needsRedraw = true;
    done(result);
}

/* What the last answers say. A node reports its own radio receiver; people
 * talking through an app are not reported by anyone. */
function talkerSpoken() {
    if (whoWaiting) return 'asking';
    if (!talkers) return 'not asked yet. Click to ask';
    if (!talkers.list.length) return 'no node answered';
    const keyed = talkers.list.filter((t) => t.keyed);
    if (keyed.length) {
        return 'keyed now: ' + keyed.slice(0, 3).map((t) => speakNode(t.node)).join('; ') +
            (keyed.length > 3 ? ', and ' + (keyed.length - 3) + ' more' : '');
    }
    const heard = talkers.list.filter((t) => t.seconds > 0)
        .sort((a, b) => a.seconds - b.seconds)[0];
    if (!heard) return 'no node reports a keyed radio';
    return 'no radio keyed now. Last was ' + speakNode(heard.node) + ', ' +
        duration(heard.seconds).spoken + ' ago';
}

function talkerShort() {
    if (whoWaiting) return 'Asking';
    if (!talkers) return '?';
    const keyed = talkers.list.filter((t) => t.keyed);
    if (!keyed.length) return 'None';
    return keyed[0].node + (keyed.length > 1 ? ' +' + (keyed.length - 1) : '');
}

function isTalking(node) {
    return !!talkers && Date.now() - talkers.at < TALKER_FRESH_MS &&
        talkers.list.some((t) => t.node === node && t.keyed);
}

/* ---- statistics ----------------------------------------------------------- */

function readFigures() {
    const raw = host_module_get_param('stats');
    if (!raw) return;
    figures = {};
    String(raw).split(';').forEach((pair) => {
        const eq = pair.indexOf('=');
        if (eq > 0) figures[pair.slice(0, eq)] = Number(pair.slice(eq + 1));
    });
    needsRedraw = true;
}

function amount(n) {
    if (n === undefined) return { short: '-', spoken: 'not known' };
    if (n < 1000) return { short: n + ' B', spoken: n + ' bytes' };
    const [v, short, word] = n < 1000000 ? [n / 1000, 'kB', 'kilobytes']
        : [n / 1000000, 'MB', 'megabytes'];
    return { short: v.toFixed(1) + ' ' + short, spoken: v.toFixed(1) + ' ' + word };
}

function duration(total) {
    if (total === undefined) return { short: '-', spoken: 'not known' };
    const h = Math.floor(total / 3600);
    const m = Math.floor(total / 60) % 60;
    const s = total % 60;
    const two = (v) => String(v).padStart(2, '0');
    const words = [[h, 'hour'], [m, 'minute'], [s, 'second']]
        .filter((p) => p[0] > 0).map((p) => p[0] + ' ' + p[1] + (p[0] === 1 ? '' : 's'));
    return {
        short: h ? h + ':' + two(m) + ':' + two(s) : m + ':' + two(s),
        spoken: words.join(' ') || '0 seconds'
    };
}

/* ---- actions -------------------------------------------------------------- */

function setMute(on) {
    muted = on;
    send('mute', muted ? 1 : 0);
    sayNav(muted ? 'Muted' : 'Not muted');
    needsRedraw = true;
}

function reconnect() {
    if (num('link') !== LINK_IDLE) {
        sayNav('Already connected to ' + speakNode(status.node));
        return;
    }
    const node = recents.length ? recents[0].node : settings.node;
    if (node) connectTo(node);
    else sayNav('No node to reconnect to');
}

function sendDigit(digit) {
    if (!num('ready')) {
        sayNav('Not connected');
        return;
    }
    send('dtmf', digit);
    dtmfSent += digit;
    needsRedraw = true;
    sayNav(DTMF_NAMES[digit] || digit);
}

/* Called with every status poll. Writes at most once. */
function pollLink() {
    if (num('mu') !== (muted ? 1 : 0)) send('mute', muted ? 1 : 0); /* lost write */
    if (num('link') === LINK_IDLE) {
        talkers = null;
        dtmfSent = '';
    }
    readLinks();
    readWho();
    if (frame().view.figures) readFigures();
}
