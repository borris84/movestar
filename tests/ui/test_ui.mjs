/* Runs the UI (src/ui, joined as the build joins it) against a stubbed Schwung
 * host and a pretend DSP. Checks
 * wiring, PTT behaviour and wording; the real host, speech, LEDs and parking are
 * only proven on the device. */
import assert from 'node:assert/strict';
import { readFileSync, writeFileSync, mkdtempSync, rmSync, readdirSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const root = new URL('../../', import.meta.url);
const source = readdirSync(new URL('src/ui/', root)).filter((f) => f.endsWith('.js')).sort()
    .map((f) => readFileSync(new URL('src/ui/' + f, root), 'utf8')).join('');
const plugin = readFileSync(new URL('src/dsp/plugin.c', root), 'utf8');

/* Every status key the UI reads must be one the DSP sends, and every param the
 * UI writes must be one the DSP handles. */
const format = plugin.slice(plugin.indexOf('"link=%d'), plugin.indexOf('(int)s.link'));
const configParts = (v) => v.split('|');
const sent = new Set([...format.replace(/"\s*\n\s*"/g, '').matchAll(/(\w+)=%/g)].map((m) => m[1]));
const read = new Set([
    ...[...source.matchAll(/\bnum\('(\w+)'\)/g)].map((m) => m[1]),
    ...[...source.matchAll(/status\.(\w+)/g)].map((m) => m[1]),
    ...[...source.matchAll(/\bid: '(\w+)', result: '(\w+)'/g)].flatMap((m) => [m[1], m[2]]),
]);
assert.ok(read.has('cfs') && read.has('str'), 'request status keys are checked');
assert.ok(read.size > 5);
for (const key of read) assert.ok(sent.has(key), 'DSP does not send status key ' + key);
const handled = new Set([...plugin.matchAll(/strcmp\(key, "(\w+)"\) == 0/g)].map((m) => m[1]));

/* Schwung keeps these "overtake_dsp:" names for itself: writing "load" or
 * "unload" destroys the running DSP, and "__ready" is answered by the host. */
const RESERVED = ['load', 'unload', '__ready'];
for (const key of RESERVED) assert.ok(!handled.has(key), 'DSP uses reserved param ' + key);

const spoken = [];
const screen = [];
let speaker = true; /* the built-in speaker is in use */
const writes = [];
const leds = {};
let headerState = '';
const files = {};
const DIR = '/data/UserData/schwung/modules/tools/movestar';
const SETTINGS = DIR + '/state/ui-settings.json';
const PASSWORD = DIR + '/secrets/password.txt';
const DIRECTORY = DIR + '/state/nodedb.txt';
const LOG_FLAG = '/data/UserData/schwung/debug_log_on';
let n_before = 0;
let autoAck = true; /* the pretend DSP acknowledges its settings */
let suspended = 0;
let now = 1000;
let dspUp = true;
const dsp = {};
const resetDsp = () => Object.assign(dsp, {
    link: 0, ready: 0, rx: 0, failed: 0, ev: 0, node: '', msg: '', tx: 0, txs: 0, rel: 0,
    why: 0, parked: 0, codec: '', buf: 80, cfg: 0, dbs: 0, dbr: 0, sts: 0, str: 0, cfs: 0,
    cfr: 0, pws: 0, pwr: 0, ls: 0, wq: 0, wr: 0, mu: 0, prc: 0, sg: 0,
    rcv: 0, rec: 0, rs: 0, rf: 0, lp: 0, lo: 0, ch: 0, rv: 0, rr: 0, rd: 0, rn: 0, ms: 0,
});
resetDsp();

Date.now = () => now;
/* The DSP's code for this launch: it ignores any write that does not start
 * with it, so the pretend DSP insists on it too. */
const SESSION = '0123456789abcdef0123456789abcdef';
let session = SESSION;
const hostSet = (k, sent) => {
    const code = /^([0-9a-f]{32})? ([\s\S]*)$/.exec(String(sent));
    assert.ok(code && (!dspUp || code[1] === session), 'write without the code: ' + k);
    const v = code[2];
    assert.ok(!RESERVED.includes(k), 'UI writes reserved param "' + k + '"');
    assert.ok(handled.has(k), 'DSP ignores param "' + k + '"');
    writes.push([k, v]);
    if (k === 'config' && autoAck) dsp.cfg = Number(String(v).split('|')[0]);
    if (k === 'mute' && autoAck) dsp.mu = Number(v);
    if (k === 'proc' && autoAck) dsp.prc = Number(String(v).split('|')[0]);
    if (k === 'rec_config' && autoAck) dsp.rcv = Number(String(v).split('|')[0]);
    if (k === 'who' && autoAck && server.who) Object.assign(dsp, { wq: Number(v), wr: server.who });
    const job = JOBS[k];
    if (!job || !autoAck) return;
    const bar = String(v).indexOf('|');
    const arg = String(v).slice(bar + 1);
    const result = job.run(arg);
    if (result === undefined) return; /* still working */
    dsp[job.id] = Number(String(v).slice(0, bar));
    dsp[job.result] = result;
};
/* What the pretend DSP's file worker does. */
const server = {
    directory: null, stats: {}, saveResult: 1,
    links: '0|', who: 1, talkers: '', figures: '', message: '',
};
const JOBS = {
    save_config: { id: 'cfs', result: 'cfr', run: (body) => {
        if (server.saveResult === 1) files[DIR + '/config.json'] = body;
        return server.saveResult;
    } },
    save_password: { id: 'pws', result: 'pwr', run: (pw) => {
        if (server.saveResult === 1) files[PASSWORD] = pw;
        return server.saveResult;
    } },
    dir_update: { id: 'dbs', result: 'dbr', run: () => {
        if (server.directory === null) return 6;
        if (files[DIRECTORY] === server.directory) return 2;
        files[DIRECTORY] = server.directory;
        return 1;
    } },
    dir_stats: { id: 'sts', result: 'str', run: (node) => {
        const access = server.stats[node];
        if (access === 'later') return undefined;
        if (access === undefined) return 3;
        files[DIR + '/state/stats.json'] =
            JSON.stringify({ node: { name: Number(node), access_webtransceiver: access } });
        return 1;
    } },
};
globalThis.__shared = {
    MoveBack: 51, MoveMainButton: 3, MoveMainKnob: 14, MovePlay: 85, MoveDelete: 119,
    MoveShift: 49,
    MovePad1: 68, Black: 0, DarkGrey: 119, Red: 127, Green: 126,
    MoveRow1: 43, MoveCopy: 60, MoveLeft: 62, MoveRight: 63, MoveStep1: 16,
    LightGrey: 118, White: 120, Blue: 33, Purple: 22, AzureBlue: 16,
    MoveRow2: 42, MoveRow3: 41, MoveRow4: 40, MoveUndo: 56, MoveMute: 88, MoveSample: 118,
    MoveUp: 55, MoveDown: 54, MoveKnob1: 71, MoveRec: 86, MoveCapture: 52, MoveLoop: 58,
    WhiteLedOff: 0, WhiteLedDim: 16, WhiteLedBright: 124,
    decodeDelta: (v) => (v === 0 ? 0 : v < 64 ? v : v - 128),
    setLED: (n, c) => { leds[n] = c; },
    setButtonLED: (n, c) => { leds['cc' + n] = c; },
    announce: (t) => spoken.push(t),
    drawMenuHeader: (title, state) => { headerState = state; }, drawMenuFooter() {},
    drawMenuList: ({ items, getLabel, getValue }) => items.forEach((i) => {
        assert.equal(typeof getLabel(i), 'string');
        assert.equal(typeof getValue(i), 'string');
    }),
};
Object.assign(globalThis, {
    clear_screen() {}, host_flush_display() {}, fill_rect() {},
    print: (x, y, text) => { assert.equal(typeof text, 'string'); screen.push(text); },
    host_file_exists: (p) => p in files,
    host_speaker_active: () => speaker,
    host_send_screenreader: (t) => spoken.push('direct:' + t),
    host_suspend_overtake: () => { suspended++; },
    host_read_file: (p) => (p in files ? files[p] : null),
    host_write_file: (p, text) => { files[p] = text; return true; },
    host_ensure_dir: () => true,
    host_module_set_param: hostSet,
    host_module_set_param_blocking: hostSet,
    host_module_get_param: (key) => {
        if (!dspUp) return null;
        if (key === 'links') return server.links;
        if (key === 'who') return server.talkers;
        if (key === 'stats') return server.figures;
        if (key === 'message') return server.message;
        if (key === 'session') return session;
        assert.equal(key, 'status');
        return Object.entries(dsp).map(([k, v]) => k + '=' + v).join(';');
    },
});

/* every name the UI imports from the host's constants must exist here too, or
 * a button would silently do nothing in this test */
for (const m of source.matchAll(/import\s*\{([^}]*)\}\s*from/g)) {
    for (const name of m[1].split(',').map((x) => x.trim()).filter(Boolean)) {
        assert.ok(name in globalThis.__shared, 'no stub for ' + name);
    }
}

/* Swap the device imports for stubs. */
const stubbed = source.replace(/import\s*\{([^}]*)\}\s*from\s*'[^']*';/g,
    (_, names) => `const {${names}} = globalThis.__shared;`);
assert.ok(!/^import /m.test(stubbed));
const dir = mkdtempSync(join(tmpdir(), 'mvui-'));
try {
    writeFileSync(join(dir, 'ui.mjs'), stubbed);
    await import(pathToFileURL(join(dir, 'ui.mjs')).href);
} finally {
    rmSync(dir, { recursive: true, force: true });
}

const tick = (ms = 150) => { now += ms; globalThis.tick(); };
const midi = (a, b, c) => globalThis.onMidiMessageInternal([a, b, c]);
const turn = (d) => midi(0xB0, 14, d > 0 ? 1 : 127);
const goto = (i) => { for (let k = 0; k < 20; k++) turn(-1); for (let k = 0; k < i; k++) turn(1); };
const click = () => midi(0xB0, 3, 127);
const play = (down) => midi(0xB0, 85, down ? 127 : 0);
const pad = (down, n = 68) => midi(down ? 0x90 : 0x80, n, down ? 100 : 0);
const last = () => spoken[spoken.length - 1];
const lastWrite = (key) => writes.filter((w) => w[0] === key).pop()?.[1];
const keyed = () => Number(lastWrite('host_state').split(',')[1]);
const connectDsp = () => {
    Object.assign(dsp, { link: 4, ready: 1, node: '506316', codec: 'g722', ev: dsp.ev + 1 });
    tick();
};
const fresh = (config, stored) => {
    resetDsp();
    for (const k of Object.keys(files)) delete files[k];
    if (config !== undefined) files[DIR + '/config.json'] = JSON.stringify(config);
    if (config && config.callsign) files[PASSWORD] = 'secret';
    Object.assign(server, { directory: null, stats: {}, saveResult: 1 });
    if (stored !== undefined) files[SETTINGS] = stored;
    writes.length = 0;
    spoken.length = 0;
    globalThis.overtakeParked = false;
    globalThis.init();
    tick();
};

/* no favorites */
fresh();
assert.match(spoken[0], /No node set/);
goto(2);
click();
assert.equal(lastWrite('connect'), undefined);

/* favorites from Schwung Manager; node numbers spoken digit by digit */
fresh({ callsign: 'N0CALL', favorites: '506316 | Newsline\n  506318\njunk\n0123\n506316 | again\n' });
assert.equal(spoken[0], 'Movestar. node 5 0 6 3 1 6, Newsline');
goto(1);
assert.equal(last(), 'Node: 5 0 6 3 1 6, Newsline');
click();
assert.equal(last(), 'Adjusting node, 5 0 6 3 1 6, Newsline. Turn, then click');
turn(1);
assert.equal(last(), '5 0 6 3 1 8');
turn(1);
assert.equal(last(), '5 0 6 3 1 8', 'it stops at the end');
turn(-1);
assert.equal(last(), '5 0 6 3 1 6, Newsline');
click();
assert.equal(last(), 'Node: 5 0 6 3 1 6, Newsline');
turn(1);
assert.match(last(), /^Connect/, 'after the second click the wheel moves again');
turn(-1);
click(); turn(1); midi(0xB0, 51, 127); /* Back */
assert.equal(last(), 'Node: 5 0 6 3 1 8', 'Back closes it too and keeps the choice');
/* leaving by a button closes it */
click(); midi(0xB0, 43, 127); midi(0xB0, 51, 127); /* track 1, Back */
turn(1);
assert.match(last(), /^Connect/);
turn(-1); click(); turn(-1); click();
now += 1000;
tick();
assert.equal(JSON.parse(files[SETTINGS]).node, '506316');
assert.ok(!files[DIR + '/config.json'].includes('"node"'), 'the Manager file is not rewritten');

/* PTT does nothing while not connected */
play(true); play(false); pad(true); pad(false);
tick();
assert.equal(keyed(), 0);
assert.equal(last(), 'Not connected');

goto(2);
click();
assert.equal(lastWrite('connect'), '506316');
Object.assign(dsp, { link: 1, node: '506316', ev: 1 });
tick();
assert.equal(last(), 'Connecting to node 5 0 6 3 1 6, Newsline');
Object.assign(dsp, { link: 4, ev: 2 });
tick();
/* a refused codec sends it back to preparing: not announced again */
n_before = spoken.length;
Object.assign(dsp, { link: 1, ev: 3 });
tick();
Object.assign(dsp, { link: 4, ev: 4 });
tick();
assert.equal(spoken.length, n_before);
pad(true); pad(false);
assert.equal(last(), 'Not connected yet', 'answered but not yet able to transmit');
Object.assign(dsp, { ready: 1, codec: 'g722' });
tick();
assert.equal(last(), 'Connected to node 5 0 6 3 1 6, Newsline, G 7 22');
assert.equal(leds[68], 119);
assert.equal(leds[75], 119);

/* pads: momentary by default, any of the bottom row; other pads ignored */
pad(true, 76); pad(true, 99);
assert.equal(keyed(), 0);
pad(true, 68);
const first = keyed();
assert.ok(first > 0);
pad(true, 70);
pad(false, 68);
assert.equal(keyed(), first, 'still held by the second pad');
pad(false, 70);
assert.equal(keyed(), 0);
midi(0x90, 69, 100); midi(0x90, 69, 0); /* note-on with zero velocity releases */
assert.equal(keyed(), 0);

/* Play: latching by default */
play(true);
const second = keyed();
assert.ok(second > 0 && second !== first, 'a new press has a new number');
play(false);
assert.equal(keyed(), second, 'latched');
pad(true); pad(false);
assert.equal(keyed(), second, 'a momentary pad does not drop the latch');

/* nothing is spoken on the air; news waits until it is clear */
dsp.tx = 3; dsp.txs = 75;
tick();
let n = spoken.length;
goto(5);
dsp.rx = 1;
tick();
assert.equal(spoken.length, n);
assert.equal(leds[68], 127);
goto(0);
play(true); play(false);
assert.equal(keyed(), 0);
dsp.tx = 0; dsp.rx = 0;
tick();
assert.equal(spoken.length, n);

/* the heartbeat repeats, one write per tick */
n = writes.length;
tick(250);
assert.equal(writes.length - n, 1);
assert.equal(writes[writes.length - 1][0], 'host_state');

/* the DSP ends a latched over by itself: the latch is forgotten */
play(true); play(false);
assert.ok(keyed() > 0);
Object.assign(dsp, { tx: 0, rel: 1, why: 4 });
tick();
assert.equal(keyed(), 0);
assert.equal(last(), 'Transmit time out');
play(true); play(false);
assert.ok(keyed() > 0, 'one press keys again (the old latch was cleared)');
play(true); play(false);

/* mode settings are separate and saved */
goto(5); click();
assert.equal(last(), 'Adjusting Play PTT, Latching. Turn, then click');
turn(1);
assert.equal(last(), 'Momentary');
click();
assert.equal(last(), 'Play PTT: Momentary');
play(true); assert.ok(keyed() > 0); play(false); assert.equal(keyed(), 0);
goto(5); click(); turn(1); turn(1);
assert.equal(last(), 'Off', 'it stops at the end');
turn(-1);
assert.equal(last(), 'Momentary', 'and goes back the other way');
turn(1); click();
assert.equal(last(), 'Play PTT: Off');
play(true); assert.equal(keyed(), 0); play(false);
goto(6); click(); turn(1); click();
assert.equal(last(), 'Pad PTT: Latching');
pad(true); pad(false); assert.ok(keyed() > 0); pad(true); pad(false); assert.equal(keyed(), 0);
/* changing the mode lets go of a latched transmission */
pad(true); pad(false); assert.ok(keyed() > 0);
click(); turn(-1); assert.equal(keyed(), 0);
turn(1); click();
now += 1000;
tick();
const stored = () => JSON.parse(files[SETTINGS]);
assert.deepEqual([stored().node, stored().play, stored().pad, stored().audio.duck],
    ['506316', 2, 1, 12]);

/* parking releases a latch, and says so only outside the air */
pad(true); pad(false);
assert.ok(keyed() > 0);
midi(0xB0, 51, 127); /* Back */
assert.equal(suspended, 1);
assert.equal(keyed(), 0);
/* ... also when the host parks the tool some other way */
globalThis.onResume();
tick();
pad(true); pad(false);
globalThis.overtakeParked = true;
tick();
assert.equal(lastWrite('host_state'), '1,0,1');

/* news while parked goes straight to the speech engine; nothing is drawn */
let drew = 0;
globalThis.clear_screen = () => drew++;
tick();
Object.assign(dsp, { link: 0, ready: 0, ev: dsp.ev + 1, msg: 'Connection lost' });
tick();
assert.equal(last(), 'direct:Connection lost');
assert.equal(drew, 0);
globalThis.overtakeParked = false;
globalThis.onResume();
tick();
assert.equal(lastWrite('host_state'), '0,0,1');

/* one-touch disconnect */
connectDsp();
pad(true); pad(false);
writes.length = 0;
midi(0xB0, 119, 127);
assert.deepEqual(writes.map((w) => w[0]), ['host_state', 'disconnect']);
assert.equal(writes[0][1], '0,0,1');

/* a link drop releases the key */
connectDsp();
pad(true); pad(false);
Object.assign(dsp, { link: 0, ready: 0, ev: dsp.ev + 1, msg: 'Disconnected by node' });
tick();
assert.equal(keyed(), 0);
assert.equal(last(), 'Disconnected by node');

/* saved choices come back; the config is resent until the DSP has it */
dspUp = false;
autoAck = false;
fresh(undefined, JSON.stringify({
    node: '506318', play: 1, pad: 2, duck: 0, codecs: ['ulaw', 'g722'], off: ['gsm'],
    keySound: 1, keyLevel: 4, endSound: 2, endLevel: 0,
}));
assert.match(spoken[0], /node 5 0 6 3 1 8/);
dsp.cfg = 0;
dspUp = true;
writes.length = 0;
tick();
let sentConfig = lastWrite('config');
let [rev, duck, cues, codecs] = configParts(sentConfig);
assert.deepEqual([duck, cues, codecs], ['0,0', '1,-10,2,-30', 'ulaw,g722,slin16,opus,adpcm']);
writes.length = 0;
tick();
assert.equal(lastWrite('config'), sentConfig, 'resent while unacknowledged');
dsp.cfg = Number(rev);
tick();
writes.length = 0;
tick();
assert.equal(lastWrite('config'), undefined);
autoAck = true;

/* the Codecs screen: on/off, priority, never all off */
const shift = (down) => midi(0xB0, 49, down ? 127 : 0);
const back = () => midi(0xB0, 51, 127);
const enabledList = () => configParts(lastWrite('config'))[3];
fresh({ favorites: '506316' });
goto(9);
click();
/* to begin with the wideband codecs are off, so mu-law is asked for first */
assert.equal(enabledList(), 'ulaw,adpcm,gsm');
assert.match(last(), /^Codecs\..*S lin 16: Off, priority 1 of 6/);
click();
assert.equal(last(), 'S lin 16 On');
assert.equal(enabledList(), 'slin16,ulaw,adpcm,gsm');
click();
assert.equal(last(), 'S lin 16 Off');
click();
turn(1); click(); /* G.722 on */
turn(1); click(); /* Opus on */
assert.equal(enabledList(), 'slin16,g722,opus,ulaw,adpcm,gsm');
turn(1); /* mu-law */
assert.equal(last(), 'mu law: On, priority 4 of 6');
shift(true);
turn(-1); turn(-1); turn(-1); turn(-1);
shift(false);
assert.equal(last(), 'mu law, priority 1');
assert.equal(enabledList(), 'ulaw,slin16,g722,opus,adpcm,gsm');
assert.deepEqual(stored().codecs.slice(0, 2), ['ulaw', 'slin16']);
for (let i = 1; i < 6; i++) { turn(1); click(); }
assert.equal(enabledList(), 'ulaw');
goto(0);
click();
assert.equal(last(), 'At least one codec must stay on');
assert.equal(enabledList(), 'ulaw');
for (let i = 0; i < 6; i++) turn(1);
assert.equal(last(), 'Default order');
shift(true); turn(1); shift(false); /* not movable: just moves the cursor */
assert.equal(last(), 'Done');
turn(-1);
click();
assert.equal(last(), 'Default order. S lin 16, G 7 22 and Opus off');
assert.equal(enabledList(), 'ulaw,adpcm,gsm');
assert.deepEqual(stored().codecs, ['slin16', 'g722', 'opus', 'ulaw', 'adpcm', 'gsm']);
/* PTT works here too; Back returns home rather than parking */
connectDsp();
pad(true); assert.ok(keyed() > 0); pad(false);
suspended = 0;
back();
assert.equal(suspended, 0);
assert.equal(last(), 'Codecs');

/* the Sounds screen */
goto(10);
click();
assert.match(last(), /^Sounds\. Key sound: Blip/);
click();
assert.equal(last(), 'Adjusting Key sound, Blip. Turn, then click');
turn(1); click();
assert.equal(last(), 'Key sound: Click');
turn(1); click(); turn(1);
assert.equal(last(), 'minus 15 decibels');
turn(-1); turn(-1);
assert.equal(last(), 'minus 25 decibels');
turn(1); turn(1); click();
assert.equal(last(), 'Key level: minus 15 decibels');
turn(1); click(); turn(1); turn(1); turn(1); click();
assert.equal(last(), 'End sound: Off');
now += 1000;
tick(); tick();
assert.equal(configParts(lastWrite('config'))[2], '1,-15,2,-20');
turn(1); turn(1); click(); /* Done */
back();
assert.equal(suspended, 1);

/* a saved choice to have every codec on is kept */
dsp.cfg = 0;
fresh({ favorites: '506316' }, '{"off":[]}');
assert.equal(configParts(lastWrite('config'))[3], 'slin16,g722,opus,ulaw,adpcm,gsm');

/* unreadable or out-of-range settings fall back to the defaults */
for (const bad of ['{', 'null', '{"node":"12","play":9,"pad":"1","duck":-1}',
    '{"codecs":"g722","off":["slin16","g722","opus","ulaw","adpcm","gsm"],"keyLevel":99}',
    '{"codecs":["zzz","gsm","gsm"],"keySound":-1}']) {
    dsp.cfg = 0;
    fresh({ favorites: '506316' }, bad);
    goto(5);
    assert.equal(last(), 'Play PTT: Latching', bad);
    const parts = configParts(lastWrite('config'));
    assert.equal(parts[2], '0,-20,0,-20', bad);
    assert.equal(parts[3].split(',').sort().join(), 'adpcm,gsm,ulaw', bad);
}

/* every menu item can be read out */
fresh({ favorites: '506316' });
for (let i = 0; i < 12; i++) {
    turn(1);
    assert.ok(!/undefined|NaN/.test(last()), last());
}
/* ---- navigation ----------------------------------------------------------- */

const CONFIG = DIR + '/config.json';
now += 1.8e12; /* a realistic clock for ages and dates */
const NODES = '2000|WB6NIL|ASL Public Hub|East\n' +
    '55553| Parrot+|enhanced parrot|Plano, TX\r\n' +
    '506316|N2DYI||Newark, NJ\n' +
    '506318|N2DYI|Blind Hams Overflow|Zachary, Louisiana\n' +
    '600000|W1AW|Club station|Newington, CT\n' +
    '600001|KW1AWX|Other|Newington, CT\n' +
    'junk line\n';
const press = (note) => { midi(0x90, note, 90); midi(0x80, note, 0); };
const cc = (n, v = 127) => midi(0xB0, n, v);
const wheelClick = () => click();
const BACK = 51, DEL = 119, LEFT = 62, RIGHT = 63, COPY = 60, TRACK1 = 43, SHIFT = 49;
const spokenSince = (n) => spoken.slice(n).join(' | ');
const configNow = () => JSON.parse(files[CONFIG]);
const startAt = (config, extra = {}) => {
    resetDsp();
    for (const k of Object.keys(files)) delete files[k];
    if (config) files[CONFIG] = JSON.stringify(config);
    if (extra.password !== false) files[PASSWORD] = 'secret';
    if (extra.directory !== false) files[DIRECTORY] = NODES;
    if (extra.log) files[LOG_FLAG] = '';
    files[SETTINGS] = JSON.stringify(Object.assign({ dbChecked: now }, extra.settings));
    Object.assign(server, { directory: NODES, stats: { 506316: '1', 2000: '1', 600000: '0' },
        saveResult: 1 });
    autoAck = true;
    writes.length = 0;
    spoken.length = 0;
    globalThis.overtakeParked = false;
    globalThis.init();
    tick(); tick(); tick(); /* settings acknowledged, startup requests answered */
};
const turnTo = (text) => {
    for (let i = 0; i < 80; i++) turn(-1);
    turn(1); turn(-1); /* reads the first item out */
    for (let i = 0; i < 80; i++) {
        if (last().startsWith(text)) return;
        turn(1);
    }
    assert.fail('no item "' + text + '", last ' + last());
};
const openItem = (text) => { turnTo(text); wheelClick(); tick(); };

/* keyboard pads, as laid out on the surface */
const PAGES = ['abcdefghijklmnopqrstuvwxyz', '1234567890.-_@!#$%&*+=?/',
    '"\'(),:;<>[\\]^`{|}~'];
const noteAt = (i) => 68 + (3 - Math.floor(i / 8)) * 8 + (i % 8);
const KEY = { case: 71, page: 72, space: 73, del: 74, done: 75 };
/* Starts on the letters page, and leaves page and case as it found them. */
function typePads(text, caps = false) {
    let page = 0;
    const initial = caps;
    for (const ch of text) {
        if (ch === ' ') { press(KEY.space); continue; }
        const low = ch.toLowerCase();
        const target = PAGES.findIndex((p) => p.includes(low));
        assert.ok(target >= 0, 'no key for ' + ch);
        while (page !== target) { press(KEY.page); page = (page + 1) % 3; }
        if (low !== ch.toUpperCase() && (ch !== low) !== caps) { press(KEY.case); caps = !caps; }
        press(noteAt(PAGES[page].indexOf(low)));
    }
    while (page !== 0) { press(KEY.page); page = (page + 1) % 3; }
    if (caps !== initial) press(KEY.case);
}
const DIGIT = { 1: 92, 2: 93, 3: 94, 4: 84, 5: 85, 6: 86, 7: 76, 8: 77, 9: 78, 0: 69 };
const typeDigits = (n) => { for (const d of String(n)) press(DIGIT[d]); };

/* every printable character can be typed */
const printable = Array.from({ length: 95 }, (_, i) => String.fromCharCode(32 + i));
for (const ch of printable) {
    assert.ok(ch === ' ' || PAGES.some((p) => p.includes(ch.toLowerCase())), 'missing ' + ch);
}

/* first run: no account, no directory */
startAt(null, { password: false, directory: false, settings: { dbChecked: 0 } });
assert.match(spoken[0], /Set your call sign and password in Account/);
assert.ok(lastWrite('dir_update'), 'the directory is fetched on first use');
assert.equal(files[DIRECTORY], NODES);
assert.ok(JSON.parse(files[SETTINGS]).dbChecked > 0);
assert.ok(!spoken.some((t) => /Directory/.test(t)), 'silently');
/* not again while it is fresh */
startAt({ callsign: 'N0CALL' });
tick(); tick();
assert.equal(lastWrite('dir_update'), undefined);
startAt({ callsign: 'N0CALL' }, { settings: { dbChecked: now - 25 * 3600 * 1000 } });
tick();
assert.ok(lastWrite('dir_update'), 'after a day it checks for changes');

/* call signs accompany node numbers, spoken letter by letter */
startAt({ callsign: 'N0CALL', favorites: '506318 | Overflow\n55553\n506316 | n2dyi' });
assert.equal(spoken[0], 'Movestar. node 5 0 6 3 1 8, N2DYI, Overflow');
screen.length = 0;
goto(1); click(); turn(1);
assert.equal(last(), '5 5 5 5 3, Parrot+');
turn(1);
assert.equal(last(), '5 0 6 3 1 6, N2DYI', 'a name equal to the call is not repeated');
click();

/* quick connect from the track button, then a number on the keypad */
cc(TRACK1);
assert.match(last(), /^Quick connect\. Recent/);
openItem('Enter node');
assert.match(last(), /^Enter a node number/);
assert.equal(leds[92], 120);
assert.equal(leds[68], 127);
assert.equal(leds[70], 126);
assert.equal(leds[95], 0);
typeDigits('60');
assert.equal(last(), '0');
press(70); /* done: too short, stays open */
assert.equal(last(), 'A node number has 4 to 7 digits');
typeDigits('00');
press(68);
assert.equal(last(), 'deleted 0');
cc(DEL);
assert.equal(last(), 'deleted 0');
typeDigits('00');
cc(LEFT);
assert.equal(last(), 'cursor after 0');
cc(RIGHT); cc(RIGHT);
assert.equal(last(), 'cursor at end, after 0');
play(true); play(false);
tick();
assert.equal(keyed(), 0, 'no transmitting from the keyboard');
screen.length = 0;
tick();
assert.ok(screen.includes('6000_'), screen.join('/'));
press(DIGIT[0]); press(DIGIT[0]);
wheelClick(); /* the wheel rests on Done after typing */
assert.equal(lastWrite('connect'), '600000');
assert.equal(leds[92], 0, 'keyboard lights cleared');
Object.assign(dsp, { link: 1, node: '600000', ev: 1 });
tick();
assert.equal(last(), 'Connecting to node 6 0 0 0 0 0, W1AW');

/* connected: recorded as recent, and shown on the step button once saved */
Object.assign(dsp, { link: 4, ready: 1, codec: 'ulaw', ev: 2 });
tick();
assert.equal(JSON.parse(files[DIR + '/state/recents.json']).list[0].node, '600000');
n = spoken.length;
cc(SHIFT); press(18); cc(SHIFT, 0); /* Shift + step 3 */
tick();
assert.equal(configNow().speed_dials, '3=600000');
assert.match(spokenSince(n), /Step 3 saved, node 6 0 0 0 0 0, W1AW/);
assert.equal(configNow().favorites, '506318 | Overflow\n55553\n506316 | n2dyi');
assert.equal(leds[18], 126, 'green: connected');
assert.equal(leds[19], 0);
press(18);
assert.match(last(), /^Already connected to node 6 0 0/);
press(19);
assert.match(last(), /^Step 4 is empty/);
dsp.link = 0; dsp.ready = 0; dsp.ev++;
tick();
assert.equal(leds[18], 118, 'grey: saved');
press(18);
assert.equal(lastWrite('connect'), '600000');

/* Copy adds the node in hand to favorites */
n = spoken.length;
cc(COPY);
tick();
assert.equal(configNow().favorites, '506318 | Overflow\n55553\n506316 | n2dyi\n600000');
assert.match(spokenSince(n), /Added node 6 0 0 0 0 0, W1AW to favorites/);
cc(COPY);
assert.equal(last(), 'Already a favorite');
cc(SHIFT); press(18); cc(SHIFT, 0);
tick();
assert.equal(configNow().speed_dials, '', 'saving the same node again clears the button');

/* recents: newest first, with how long ago */
Object.assign(dsp, { link: 4, ready: 1, node: '2000', ev: dsp.ev + 1 });
tick();
dsp.link = 0; dsp.ready = 0; dsp.ev++;
tick();
now += 5 * 60000;
cc(TRACK1);
openItem('Recent');
assert.match(last(), /^Recent nodes\. node 2 0 0 0, WB6NIL: 5 minutes ago/);
turn(1);
assert.match(last(), /^node 6 0 0 0 0 0, W1AW/);
suspended = 0;
cc(BACK);
assert.equal(last(), 'Recent');
cc(BACK);
assert.match(last(), /^Node: /, 'home, where the cursor was');
assert.equal(suspended, 0, 'Back walks out of the menus first');
cc(BACK);
assert.equal(suspended, 1);

/* favorites: reorder, rename, remove, add; other lines kept */
startAt({ callsign: 'N0CALL', extra: 7,
    favorites: '# my nodes\n506318 | Overflow\n\n55553 | Parrot' });
cc(TRACK1);
openItem('Favorites');
assert.match(last(), /^Favorites\..*node 5 0 6 3 1 8/);
cc(SHIFT); turn(1); cc(SHIFT, 0);
tick();
assert.equal(configNow().favorites, '# my nodes\n55553 | Parrot\n\n506318 | Overflow');
assert.equal(configNow().extra, 7, 'settings we do not know are kept');
assert.equal(last(), 'node 5 0 6 3 1 8, N2DYI, Overflow, position 2');
wheelClick(); /* its card */
assert.match(last(), /^node 5 0 6 3 1 8.*\. Connect$/);
turnTo('Rename');
wheelClick();
assert.match(last(), /^Name for node 5 0 6 3 1 8.* Now: /);
for (let i = 0; i < 8; i++) cc(DEL);
assert.equal(last(), 'deleted O');
typePads('Net | 2');
press(KEY.done);
tick();
assert.match(configNow().favorites, /506318 \| Net {3}2$/);
turnTo('Favorite');
n = spoken.length;
wheelClick();
tick();
assert.equal(configNow().favorites, '# my nodes\n55553 | Parrot');
assert.match(spokenSince(n), /Removed from favorites/);
cc(BACK);
turnTo('Add node');
wheelClick();
typeDigits('2000');
press(70);
tick();
assert.equal(configNow().favorites, '# my nodes\n55553 | Parrot\n2000');

/* call signs reach the speech engine whole and in capitals; numbers do not */
startAt({ callsign: 'n0call', favorites: '506316 | n2dyi portable\n55553 | 70cm 9a1aa/p' });
assert.equal(spoken[0], 'Movestar. node 5 0 6 3 1 6, N2DYI, N2DYI portable');
goto(1); click(); turn(1);
assert.equal(last(), '5 5 5 5 3, Parrot+, 70cm 9A1AA/P');
click();
goto(12); click();
assert.match(last(), /Call sign: N0CALL$/);
click();
assert.match(last(), /Now: N0CALL$/);
cc(BACK);

/* a node card: where it is, and whether it takes app logins */
startAt({ callsign: 'N0CALL', favorites: '600000' });
cc(TRACK1); openItem('Favorites'); n = spoken.length; wheelClick(); tick();
assert.ok(!/App logins not/.test(spokenSince(n)), 'does not talk over the introduction');
tick(10000);
assert.match(spokenSince(n), /App logins not accepted/);
assert.equal(lastWrite('dir_stats').split('|')[1], '600000');
turnTo('About');
assert.equal(last(), 'About: Club station, Newington, CT');
turnTo('App logins');
assert.equal(last(), 'App logins: not accepted');
server.stats[600000] = '1';
wheelClick(); tick(10000);
assert.equal(last(), 'App logins allowed');
/* leaving the card first: nothing said about it */
server.stats[600000] = '0';
wheelClick(); tick(100); cc(BACK);
n = spoken.length;
tick(10000);
assert.ok(!/App logins/.test(spokenSince(n)));
wheelClick(); tick(10000);
turnTo('Connect'); wheelClick();
assert.equal(lastWrite('connect'), '600000');
assert.equal(dsp.link, 0);

/* search by call sign, number and place */
startAt({ callsign: 'N0CALL' });
cc(TRACK1); openItem('Search');
assert.match(last(), /^Search\./);
press(KEY.done);
assert.equal(last(), 'Type at least 2 characters');
typePads('qqq');
press(KEY.done);
assert.equal(last(), 'Nothing found');
for (let i = 0; i < 3; i++) cc(DEL);
typePads('w1aw');
n = spoken.length;
press(KEY.done); tick();
assert.match(spokenSince(n), /2 nodes\. node 6 0 0 0 0 0, W1AW: Club station, Newington, CT/,
    'the exact call sign comes first');
turn(1);
assert.match(last(), /^node 6 0 0 0 0 1, KW1AWX/);
turnTo('Search again'); wheelClick();
typePads('newington club');
press(KEY.done);
assert.match(last(), /^1 node\. node 6 0 0 0 0 0/);
turnTo('Search again'); wheelClick();
typePads('5063');
press(KEY.done);
assert.match(last(), /^2 nodes\. node 5 0 6 3 1 6/);
cc(BACK);
assert.equal(last(), 'Search', 'searching again replaces the old results');

/* the wheel types too, and Back cancels */
openItem('Search');
turn(1);
assert.equal(last(), 'a');
turn(1); wheelClick(); wheelClick();
assert.equal(last(), 'b');
for (let i = 0; i < 90; i++) turn(1);
assert.equal(last(), 'capitals off');
turn(-1); assert.equal(last(), 'delete');
wheelClick();
assert.equal(last(), 'deleted b');
cc(SHIFT); cc(SHIFT, 0);
assert.equal(last(), 'capitals');
cc(BACK);
assert.match(last(), /^Cancelled\. Search$/);
assert.equal(leds[75], 0);

/* account: call sign */
startAt({ favorites: '2000' }, { password: false });
goto(12); click(); tick();
assert.match(last(), /^Account\. Call sign: not set/);
click();
typePads('n0', true);
press(KEY.done);
assert.match(last(), /at least 3/);
for (let i = 0; i < 2; i++) cc(DEL);
typePads('n0call', true);
n = spoken.length;
press(KEY.done); tick();
assert.equal(configNow().callsign, 'N0CALL');
assert.equal(configNow().favorites, '2000');
assert.match(spokenSince(n), /Call sign saved, N0CALL/);

/* password: every key spoken with its case, never the whole thing */
turnTo('Password');
assert.equal(last(), 'Password: Not set');
wheelClick();
assert.match(last(), /^AllStarLink password\./);
n = spoken.length;
typePads('aB3');
assert.equal(spokenSince(n), 'a | capitals | capital B | numbers and symbols | 3 | ' +
    'more symbols | letters | lower case');
cc(DEL);
assert.equal(last(), 'deleted 3');
cc(LEFT);
assert.equal(last(), 'cursor after a');
cc(RIGHT);
assert.equal(last(), 'cursor at end, after capital B');
screen.length = 0;
tick();
assert.ok(screen.includes('**_'), screen.join('/'));
assert.ok(!screen.join('').includes('aB'));
n = spoken.length;
press(KEY.done); tick();
assert.equal(files[PASSWORD], 'aB');
assert.match(spokenSince(n), /Password saved/);
assert.ok(!spoken.some((t) => t.includes('aB')), 'never read back');
assert.ok(!Object.entries(files).some(([k, v]) => k !== PASSWORD && String(v).includes('aB')));
/* nothing typed: unchanged */
turnTo('Password'); wheelClick();
writes.length = 0;
press(KEY.done);
assert.equal(last(), 'Password unchanged');
assert.equal(lastWrite('save_password'), undefined);

/* with Schwung's debug log on, speaking a password records it: warn first */
startAt({ callsign: 'N0CALL' }, { log: true });
goto(12); click(); turnTo('Password'); wheelClick();
assert.match(last(), /^Warning\..*including each password character.*Done$/);
wheelClick(); /* the first choice backs out */
assert.equal(last(), 'Password: Saved');
wheelClick(); turn(1); wheelClick();
assert.match(last(), /^AllStarLink password\./);
cc(BACK);
assert.match(last(), /^Cancelled\. Password: Saved/);

/* a save that fails is reported, and the screen follows the file again */
startAt({ callsign: 'N0CALL' });
server.saveResult = 6;
n = spoken.length;
goto(2); cc(COPY);
startAt({ callsign: 'N0CALL', favorites: '2000' });
server.saveResult = 6;
n = spoken.length;
cc(TRACK1); openItem('Favorites'); wheelClick(); turnTo('Favorite'); wheelClick(); tick();
assert.match(spokenSince(n), /Could not save settings/);
now += 2000; tick();
turnTo('Favorite');
assert.equal(last(), 'Favorite: Yes');
/* a lost write is sent again */
server.saveResult = 1;
autoAck = false;
writes.length = 0;
wheelClick();
const firstSave = lastWrite('save_config');
writes.length = 0;
tick(1100);
assert.equal(lastWrite('save_config'), firstSave);
autoAck = true;
tick(1100); tick();
assert.equal(configNow().favorites, '');
/* a damaged settings file is never overwritten */
startAt({ callsign: 'N0CALL' });
files[CONFIG] = '{"callsign":';
now += 2000; tick();
writes.length = 0;
cc(COPY);
assert.equal(last(), 'No node to add');
files[SETTINGS] = JSON.stringify({ node: '2000', dbChecked: now });
globalThis.init(); tick();
cc(COPY);
assert.match(last(), /damaged/);
assert.equal(lastWrite('save_config'), undefined);
assert.equal(files[CONFIG], '{"callsign":');

/* the directory can be updated by hand */
startAt({ callsign: 'N0CALL' });
goto(12); click(); turnTo('Node directory');
assert.equal(last(), 'Node directory: 6 nodes. Click to update');
n = spoken.length;
wheelClick(); tick();
assert.match(spokenSince(n), /Downloading the node directory \| The directory is up to date/);
server.directory = NODES + '700000|K9XYZ|New|Here\n';
n = spoken.length;
wheelClick(); tick();
assert.match(spokenSince(n), /Directory updated, 7 nodes/);
server.directory = null;
n = spoken.length;
wheelClick(); tick();
assert.match(spokenSince(n), /download failed/);

/* opening the keyboard ends a latched transmission */
startAt({ callsign: 'N0CALL' });
Object.assign(dsp, { link: 4, ready: 1, node: '2000', codec: 'ulaw', ev: 1 });
tick();
play(true); play(false);
assert.ok(keyed() > 0, 'latched');
cc(TRACK1); goto(2); click(); /* Enter node; menus are silent while keyed */
assert.equal(keyed(), 0, 'not on the air while typing');
cc(BACK);
tick();
assert.equal(keyed(), 0, 'and the latch is forgotten');

/* parking from the keyboard puts it away */
cc(TRACK1); openItem('Enter node');
globalThis.overtakeParked = true;
tick();
globalThis.overtakeParked = false;
globalThis.onResume();
assert.match(last(), /Movestar resumed/);

/* nothing anywhere reads out "undefined" */
assert.ok(!spoken.some((t) => /undefined|NaN|null|\[object/.test(t)));

/* ---- the link: connected nodes, talker, statistics, DTMF ------------------ */

const NODES_CC = 42, STATS_CC = 41, DTMF_CC = 40, UNDO = 56, MUTE = 88, SAMPLE = 118,
    PLAY_CC = 85;
const setLinks = (text) => {
    dsp.ls++;
    server.links = dsp.ls + '|' + text;
};
const online = (node = '506316') => {
    Object.assign(dsp, { link: 4, ready: 1, node: node, codec: 'ulaw', ev: dsp.ev + 1 });
    tick(); tick();
};
const startLink = () => {
    startAt({ callsign: 'N0CALL' });
    Object.assign(server, { links: '0|', who: 1, talkers: '', figures: '' });
};

/* not connected */
startLink();
cc(NODES_CC);
assert.equal(last(), 'Not connected. Done');
cc(BACK);
cc(SAMPLE);
assert.equal(last(), 'Not connected');
cc(UNDO);
assert.equal(last(), 'No node to reconnect to');
cc(DTMF_CC);
assert.match(last(), /Not connected\. Pads are .*: 1$|Not connected\. Pads are .* 1$/);
writes.length = 0;
press(92);
assert.equal(last(), 'Not connected');
assert.equal(lastWrite('dtmf'), undefined);

/* the connected nodes list */
startLink();
online();
setLinks('T2000,R506318,TW1AW,CK1ABC,T2000,junk,R000000');
tick();
cc(NODES_CC);
assert.match(last(), /^4 other nodes linked\. Who is transmitting: not asked yet/);
turn(1);
assert.equal(last(), 'node 5 0 6 3 1 6, N2DYI: the node you are connected to');
turn(1);
assert.equal(last(), 'node 2 0 0 0, WB6NIL');
turn(1);
assert.equal(last(), 'node 5 0 6 3 1 8, N2DYI: monitor only');
turn(1);
assert.equal(last(), 'W1AW: app user');
cc(COPY);
assert.equal(last(), 'No node to add', 'a person is not a node');
turn(1);
assert.equal(last(), 'K1ABC: app user, connecting');
turn(1);
assert.equal(last(), 'The node shortened this list');
turn(1);
assert.equal(last(), 'Done');
/* the list changes under the cursor: it stays on the same node */
for (let i = 0; i < 4; i++) turn(-1);
assert.match(last(), /^node 5 0 6 3 1 8/);
setLinks('T55553,T600000,T2000,R506318');
tick();
turn(1); turn(-1);
assert.match(last(), /^node 5 0 6 3 1 8/);
wheelClick(); tick();
assert.match(spokenSince(spoken.length - 3), /node 5 0 6 3 1 8.*Connect/);
cc(BACK);

/* who is transmitting: only when asked */
assert.equal(lastWrite('who'), undefined);
for (let i = 0; i < 12; i++) turn(-1);
server.talkers = '2000,1,0;506318,0,40';
n = spoken.length;
wheelClick(); tick();
assert.ok(lastWrite('who'));
assert.match(spokenSince(n), /Asking \| keyed now: node 2 0 0 0, WB6NIL/);
for (let i = 0; i < 4; i++) turn(1);
assert.equal(last(), 'node 2 0 0 0, WB6NIL: keyed');
for (let i = 0; i < 12; i++) turn(-1);
server.talkers = '2000,0,300;506318,0,40;55553,0,0';
wheelClick(); tick(10000);
assert.match(last(), /no radio keyed now\. Last was node 5 0 6 3 1 8, N2DYI, 40 seconds ago/);
server.who = 2;
wheelClick(); tick(10000);
assert.match(last(), /^Asked a moment ago\. no radio keyed/);
server.who = 1;
server.talkers = '';
wheelClick(); tick(10000);
assert.equal(last(), 'no node answered');
/* an answer that never comes is given up on */
server.who = 0;
wheelClick(); tick(7000);
turn(1); turn(-1);
assert.match(last(), /^Who is transmitting: no node answered/);

/* Where am I: a summary at once, the talker once that has been said */
startLink();
online();
setLinks('T2000');
tick();
server.talkers = '2000,1,0';
n = spoken.length;
cc(SAMPLE); tick(100);
assert.match(spokenSince(n), /^Connected to node 5 0 6 3 1 6, N2DYI, mu law\. 1 other node$/);
tick(15000);
assert.match(last(), /^Talking: keyed now: node 2 0 0 0/);
/* leave before the answer is spoken: it is dropped */
cc(SAMPLE); tick(100); cc(BACK);
n = spoken.length;
tick(15000);
assert.ok(!/Talking:/.test(spokenSince(n)));

/* mute */
cc(MUTE);
assert.equal(last(), 'Muted');
assert.equal(lastWrite('mute'), '1');
tick();
assert.equal(leds['cc88'], 124);
dsp.mu = 0; writes.length = 0; tick();
assert.equal(lastWrite('mute'), '1', 'sent again if lost');
dsp.link = 0; dsp.ready = 0; dsp.ev++; tick();
online('2000');
assert.match(last(), /, mu law, muted$/);
cc(MUTE);
assert.equal(last(), 'Not muted');

/* Undo reconnects to the last node */
dsp.link = 0; dsp.ready = 0; dsp.ev++; tick();
assert.equal(leds['cc56'], 16, 'Undo lit when there is somewhere to go back to');
cc(SAMPLE);
assert.equal(last(), 'Not connected. Undo reconnects to node 2 0 0 0, WB6NIL');
writes.length = 0;
cc(UNDO);
assert.equal(lastWrite('connect'), '2000');
Object.assign(dsp, { link: 1, node: '2000', ev: dsp.ev + 1 }); tick();
cc(UNDO);
assert.match(last(), /^Already connected to node 2 0 0 0/);

/* statistics */
startLink();
online();
server.figures = 'au=15520;ad=1630000;wu=999;wd=2048;tu=20;td=30;pu=100;pd=200;rs=0;' +
    'fd=995;late=1;lost=5;skip=0;rtt=-1;secs=3725;txs=65';
cc(STATS_CC); tick();
assert.match(last(), /^Statistics\. Connected to: node 5 0 6/);
const row = (name) => { turnTo(name); return last(); };
assert.equal(row('Connected for'), 'Connected for: 1 hour 2 minutes 5 seconds');
assert.equal(row('You transmitted'), 'You transmitted for: 1 minute 5 seconds');
assert.equal(row('Audio sent'), 'Audio sent: 15.5 kilobytes');
assert.equal(row('Audio received'), 'Audio received: 1.6 megabytes');
assert.equal(row('All data sent'), 'All data sent: 999 bytes');
assert.equal(row('Audio frames lost'), 'Audio frames lost: 5, 0.5 percent');
assert.equal(row('Round trip'), 'Round trip time: not measured yet');
server.figures = server.figures.replace('rtt=-1', 'rtt=85');
tick();
turn(1); turn(-1);
assert.equal(last(), 'Round trip time: 85 milliseconds');

/* DTMF: pads become a keypad; they do not transmit */
startLink();
online();
play(true); play(false);
assert.ok(keyed() > 0);
cc(DTMF_CC); tick();
assert.equal(keyed(), 0, 'a latched transmission ends');
assert.equal(leds[68], 120);
assert.equal(leds[75], 0);
writes.length = 0;
const sentDigits = () => writes.filter((w) => w[0] === 'dtmf').map((w) => w[1]).join('');
press(68); assert.equal(last(), 'star');
press(94); press(84); press(95); press(71);
press(70); assert.equal(last(), 'pound');
press(72); /* an unused pad */
assert.equal(sentDigits(), '*34AD#');
tick(300);
assert.equal(keyed(), 0);
tick();
play(true); play(false);
assert.ok(keyed() > 0, 'Play still talks');
press(93);
assert.equal(sentDigits(), '*34AD#2', 'digits go while talking, silently');
play(true); play(false); tick();
turn(1); turn(1);
assert.equal(last(), '3');
wheelClick();
assert.equal(sentDigits(), '*34AD#23');
cc(BACK); tick();
assert.equal(leds[68], 119, 'pads are push to talk again');
writes.length = 0;
pad(true); assert.ok(keyed() > 0); pad(false);

/* the same screens from the home menu */
startLink();
online();
goto(4); click();
assert.equal(last(), 'Link. Nodes');
assert.equal(spoken.some((t) => /undefined|NaN|null|\[object/.test(t)), false);
for (const [item, expected] of [['Statistics', /^Statistics/], ['DTMF keypad', /^D T M F/],
    ['Where am I', /^Connected to node/]]) {
    turnTo(item);
    n = spoken.length;
    wheelClick();
    assert.match(spoken[n], expected, item);
    cc(BACK);
    tick(10000);
}
turnTo('Mute'); wheelClick();
assert.equal(last(), 'Muted');
turnTo('Reconnect'); wheelClick();
assert.match(last(), /^Already connected/);
assert.ok(!spoken.some((t) => /undefined|NaN|null|\[object/.test(t)));

/* ---- audio ---------------------------------------------------------------- */

/* The UI and chain.c must agree on the order of a chain's numbers, and every
 * value the UI can choose must be inside the range the DSP accepts. */
const chainC = readFileSync(new URL('src/dsp/chain.c', root), 'utf8');
const dspFields = ['denoise', 'gain_db', 'eq_on', 'low.freq', 'low.gain', 'mid.freq',
    'mid.gain', 'mid.q', 'high.freq', 'high.gain', 'comp_on', 'threshold_db', 'ratio',
    'attack_ms', 'release_ms', 'makeup_db', 'agc_on', 'agc_target_db', 'agc_max_db',
    'limit_on', 'limit_db'];
const uiKeys = [...source.slice(source.indexOf('const CHAIN = {'),
    source.indexOf('/* settings outside the chains'))
    .matchAll(/^    (\w+): \[/gm)].map((m) => m[1]);
assert.equal(uiKeys.length, dspFields.length);
const ranges = {};
for (const m of chainC.matchAll(/clampf\(v\[(\d+)\], (-?[\d.]+)f?, (-?[\d.]+)f?\)/g)) {
    ranges[Number(m[1])] = [Number(m[2]), Number(m[3])];
}
assert.ok(Object.keys(ranges).length >= 16);
const steps = (a, b, s) => Array.from({ length: Math.floor((b - a) / s) + 1 }, (_, i) => a + i * s);
const chainSource = source.slice(source.indexOf('const CHAIN = {'),
    source.indexOf('/* settings outside the chains'));
const chainSpec = new Function('steps', chainSource + 'return CHAIN;')(steps);
uiKeys.forEach((key, i) => {
    if (!ranges[i]) return; /* on/off */
    for (const v of chainSpec[key][1]) {
        assert.ok(v >= ranges[i][0] && v <= ranges[i][1], key + ' ' + v + ' outside DSP range');
    }
});

const UP = 55, DOWN = 54;
const procParts = () => lastWrite('proc').split('|');
const chainValue = (chain, key) =>
    Number(procParts()[chain === 'tx' ? 1 : 2].split(',')[uiKeys.indexOf(key)]);
const settingsNow = () => JSON.parse(files[SETTINGS]);
const knob = (k, dir = 1) => midi(0xB0, 71 + k, dir > 0 ? 1 : 127);
const touch = (k) => { midi(0x90, k, 127); midi(0x90, k, 0); };
const startAudio = (audio) => {
    speaker = true;
    startAt({ callsign: 'N0CALL' }, { settings: audio ? { audio } : {} });
};

/* what the DSP gets at the start: everything off, and acknowledged */
startAudio();
assert.equal(procParts()[1], '0,0,0,120,0,1000,0,1,3000,0,0,-20,3,10,150,0,0,-18,20,0,-3');
assert.equal(procParts()[3], '0,-10');
assert.equal(procParts()[4], '1');
assert.equal(configParts(lastWrite('config'))[1], '12,0');
writes.length = 0;
tick(); tick();
assert.equal(lastWrite('proc'), undefined, 'not resent once taken');
/* resent until the DSP has it */
autoAck = false;
cc(UP);
writes.length = 0;
goto(7); click(); openItem('Microphone'); turnTo('Noise removal'); wheelClick(); tick();
const unacked = lastWrite('proc');
assert.ok(unacked);
writes.length = 0;
tick(200);
assert.equal(lastWrite('proc'), unacked);
autoAck = true;
tick(200); tick(200); writes.length = 0; tick(200);
assert.equal(lastWrite('proc'), undefined);

/* the Audio menu: on/off items flip, numbers open for adjusting */
startAudio();
goto(7); click();
assert.match(last(), /^Audio\. Volume: 0 decibels$/);
openItem('Microphone');
assert.match(last(), /^Microphone processing\. The limiter is always on\. Noise removal: Off$/);
wheelClick();
assert.equal(last(), 'Noise removal: On');
assert.equal(chainValue('tx', 'denoise'), 1);
turn(1);
assert.equal(last(), 'Microphone gain: 0 decibels');
wheelClick();
assert.match(last(), /^Adjusting Microphone gain, 0 decibels/);
turn(1); turn(1); turn(1);
assert.equal(last(), 'plus 3 decibels');
tick(200);
assert.equal(chainValue('tx', 'gain'), 3);
turn(-1);
assert.equal(last(), 'plus 2 decibels');
wheelClick();
assert.equal(last(), 'Microphone gain: plus 2 decibels', 'a click closes it');
turn(1);
assert.equal(last(), 'Equalizer: Off', 'and the wheel moves again');
turn(-1); wheelClick();
cc(BACK);
assert.equal(last(), 'Microphone gain: plus 2 decibels', 'Back closes it too');
cc(BACK);
assert.equal(last(), 'Microphone');
tick(500);
assert.equal(settingsNow().audio.tx.gain, 2);
assert.equal(settingsNow().audio.tx.denoise, 1);

/* limits */
openItem('Microphone'); turnTo('Microphone gain'); wheelClick();
for (let i = 0; i < 60; i++) turn(1);
assert.equal(last(), 'plus 30 decibels');
for (let i = 0; i < 80; i++) turn(-1);
assert.equal(last(), 'minus 20 decibels');
cc(BACK);
openItem('Reset');
assert.equal(last(), 'Microphone processing reset, all off');
tick();
assert.equal(chainValue('tx', 'gain'), 0);

/* the equaliser page, and the knobs following the page */
openItem('Equalizer settings');
assert.match(last(), /^Microphone equalizer\. Low frequency: 120 hertz$/);
touch(0);
assert.equal(last(), 'Low frequency: 120 hertz');
knob(0); assert.equal(last(), '150 hertz');
touch(5);
assert.equal(last(), 'High frequency: 3 kilohertz');
knob(6, -1); knob(6, -1);
assert.equal(last(), 'minus 2 decibels');
touch(4); assert.equal(last(), 'Middle Q: 1');
touch(7);
assert.equal(last(), 'Knob 8 not used here');
tick(200);
assert.equal(chainValue('tx', 'lf'), 150);
assert.equal(chainValue('tx', 'hg'), -2);
openItem('Make flat');
tick(200);
assert.equal(chainValue('tx', 'hg'), 0);
assert.equal(chainValue('tx', 'lf'), 150, 'only the gains');
cc(BACK); cc(BACK);

/* incoming has its own chain */
openItem('Incoming'); openItem('Automatic gain'); tick(200);
assert.equal(chainValue('rx', 'agcOn'), 1);
assert.equal(chainValue('tx', 'agcOn'), 0);
openItem('Limiter'); tick(200);
assert.equal(chainValue('rx', 'limOn'), 1);

/* knobs elsewhere */
startAudio();
const homeKnobs = ['Volume: 0 decibels', 'Microphone gain: 0 decibels',
    'Sidetone level: minus 10 decibels', 'Background volume cut: minus 12 decibels',
    'Key and end sound level: minus 20 decibels', 'Microphone noise removal: Off',
    'Incoming noise removal: Off', 'Microphone compressor threshold: Off'];
homeKnobs.forEach((text, k) => { touch(k); assert.equal(last(), text); });
n = spoken.length;
midi(0x90, 3, 0); midi(0x80, 3, 0);
assert.equal(spoken.length, n, 'lifting the finger says nothing');
writes.length = 0;
knob(0, -1); knob(0, -1);
assert.equal(last(), 'minus 2 decibels');
tick(200);
assert.equal(configParts(lastWrite('config'))[1], '12,-2');
knob(3); knob(3);
assert.equal(last(), 'minus 16 decibels');
knob(4); tick(200);
assert.equal(configParts(lastWrite('config'))[2], '0,-15,0,-15');
knob(5); knob(6); tick(200);
assert.equal(chainValue('tx', 'denoise'), 1);
assert.equal(chainValue('rx', 'denoise'), 1);
knob(5, -1); assert.equal(last(), 'Off');
knob(7);
assert.equal(last(), 'minus 10 decibels');
knob(7); knob(7); tick(200);
assert.equal(chainValue('tx', 'compOn'), 1);
assert.equal(chainValue('tx', 'th'), -18);
knob(7, -1); knob(7, -1); knob(7, -1);
assert.equal(last(), 'Off');
tick(200);
assert.equal(chainValue('tx', 'compOn'), 0);

/* + and - */
cc(UP); cc(UP);
assert.equal(last(), 'Volume 0 decibels');
cc(DOWN);
assert.equal(last(), 'Volume minus 1 decibel');
tick(200);
assert.equal(configParts(lastWrite('config'))[1], '16,-1');
/* silently while talking */
online();
play(true); play(false); tick();
n = spoken.length;
cc(UP); knob(1);
assert.equal(spoken.length, n);
play(true); play(false);

/* sidetone: warned first, whichever way it is switched on */
startAudio();
goto(7); click(); openItem('Sidetone');
assert.match(last(), /^Sidetone: hear yourself while talking\. Sidetone: Off$/);
wheelClick();
assert.match(last(), /^Warning\..*feed back.*Done$/);
wheelClick();
assert.equal(last(), 'Sidetone: Off', 'the first choice backs out');
wheelClick(); turn(1); wheelClick();
assert.equal(last(), 'Sidetone on, muted while the built-in speaker is in use');
tick(200);
assert.equal(procParts()[3], '1,-10');
turnTo('Sidetone is');
assert.equal(last(), 'Sidetone is: muted while the built-in speaker is in use');
speaker = false;
tick();
assert.equal(lastWrite('host_state').split(',')[2], '0', 'the DSP is told at once');
turn(-1); turn(1);
assert.equal(last(), 'Sidetone is: heard while you talk');
n = spoken.length;
speaker = true;
tick();
assert.match(spokenSince(n), /Sidetone muted: headphones disconnected/);
turnTo('Sidetone: On'); wheelClick();
assert.equal(last(), 'Sidetone: Off', 'switching off needs no warning');
n = spoken.length;
speaker = false; tick(); speaker = true; tick();
assert.ok(!/Sidetone muted/.test(spokenSince(n)));
cc(BACK);
turnTo('Sidetone'); wheelClick(); knob(0);
assert.match(last(), /^Warning\./);
cc(BACK);
tick(500);
assert.equal(settingsNow().audio.side, 0);
/* turning it further off with the knob: nothing to warn about */
knob(0, -1);
assert.equal(last(), 'Off');

/* saved audio settings come back; nonsense falls back to the defaults */
startAudio({ tx: { gain: 6, denoise: 1, mf: 999, th: 'x' }, rx: 5, volume: 99, duck: 6,
    side: 1, sideDb: -14 });
assert.equal(chainValue('tx', 'gain'), 6);
assert.equal(chainValue('tx', 'denoise'), 1);
assert.equal(chainValue('tx', 'mf'), 1000);
assert.equal(chainValue('tx', 'th'), -20);
assert.equal(procParts()[3], '1,-14');
assert.equal(configParts(lastWrite('config'))[1], '6,0');

/* the statistics show what the processing costs */
startAudio();
online();
server.figures = 'load=87;peak=2400';
cc(STATS_CC); tick();
turnTo('Engine load');
assert.equal(last(), 'Engine load: 8.7 percent of one core');
turn(1);
assert.equal(last(), 'Longest engine pass: 2.4 milliseconds');

/* ---- recording ------------------------------------------------------------ */

const REC = 86, CAPTURE = 52, LOOP = 58;
const sinceWrites = (n, key) => writes.slice(n).filter((w) => w[0] === key).map((w) => w[1]);
const startRecording = (rec) => {
    speaker = true;
    startAt({ callsign: 'N0CALL' }, { settings: rec ? { rec } : {} });
    tick(200);
};
const dspEvent = (result, seconds = 0, files = 0, more = {}) => {
    Object.assign(dsp, { rv: dsp.rv + 1, rr: result, rd: seconds, rn: files }, more);
    tick();
};

/* the DSP gets the settings at the start, in the order and ranges it reads */
startRecording();
assert.equal(lastWrite('rec_config').split('|')[1], '0,500,1,5,15,0,0');
const recDsp = plugin.slice(plugin.indexOf('static void record_settings'),
    plugin.indexOf('static void store_request'));
assert.match(recDsp, /&rev, &mode, &pause, &outgoing, &buffer, &file,\s+&full, &log/);
assert.match(recDsp, /within\(pause, 0, 2000,/);
assert.match(recDsp, /within\(buffer, 0, 15,/);
assert.match(recDsp, /within\(file, 1, 60,/);

/* a lost write is sent again */
autoAck = false;
let mark = writes.length;
dsp.rcv = 0;
tick(200); tick(200);
assert.ok(sinceWrites(mark, 'rec_config').length >= 2);
autoAck = true;
tick(200);
mark = writes.length;
tick(200); tick(200);
assert.equal(sinceWrites(mark, 'rec_config').length, 0);

/* the Record button, announced from what the DSP reports */
assert.equal(leds.cc86, 119);
mark = writes.length;
cc(REC);
cc(REC, 0);
assert.deepEqual(sinceWrites(mark, 'record'), ['1']);
n = spoken.length;
dspEvent(1, 0, 0, { rec: 1 });
assert.match(spokenSince(n), /^Recording$/);
assert.equal(leds.cc86, 127);
assert.match(headerState, /^REC/);
dsp.rs = 65;
tick();
mark = writes.length;
cc(REC);
assert.deepEqual(sinceWrites(mark, 'record'), ['0']);
n = spoken.length;
dspEvent(2, 125, 3, { rec: 0 });
assert.equal(spokenSince(n), 'Recording stopped, 2 minutes 5 seconds, 3 files');
assert.equal(leds.cc86, 119);
assert.equal(headerState, '');
n = spoken.length;
dspEvent(2, 3600, 1);
assert.equal(spokenSince(n), 'Recording stopped, 1 hour');
n = spoken.length;
dspEvent(2, 0, 0);
assert.equal(spokenSince(n), 'Recording stopped, nothing recorded');
n = spoken.length;
dspEvent(5);
assert.match(spokenSince(n), /Storage is nearly full/);
n = spoken.length;
dspEvent(6);
assert.match(spokenSince(n), /Recording failed/);
/* a quick second press before the next report still stops */
mark = writes.length;
cc(REC); cc(REC);
assert.deepEqual(sinceWrites(mark, 'record'), ['1', '0']);

/* news waits while transmitting; in the background it goes to the speech engine */
connectDsp();
pad(true); dsp.tx = 3; tick();
n = spoken.length;
dspEvent(1, 0, 0, { rec: 1 });
assert.ok(!/Recording/.test(spokenSince(n)));
pad(false); dsp.tx = 0; tick(); tick();
assert.match(spokenSince(n), /Recording/);
assert.match(headerState, /^REC/);
globalThis.overtakeParked = true;
now += 5000;
n = spoken.length;
dspEvent(5, 20, 1, { rec: 0 });
assert.match(spokenSince(n), /^direct:Storage is nearly full/);
globalThis.overtakeParked = false;

/* Capture saves recent audio */
startRecording();
now += 5000;
mark = writes.length;
cc(CAPTURE);
assert.equal(last(), 'Nothing to save yet');
assert.equal(sinceWrites(mark, 'capture').length, 0);
dsp.ch = 300; tick();
assert.equal(leds.cc52, 16);
cc(SHIFT); cc(CAPTURE); cc(SHIFT, 0); /* Schwung's own */
assert.equal(sinceWrites(mark, 'capture').length, 0);
cc(CAPTURE); cc(CAPTURE, 0);
assert.equal(sinceWrites(mark, 'capture').length, 1);
n = spoken.length;
dspEvent(3, 300, 1);
assert.equal(spokenSince(n), 'Saved the last 5 minutes');
n = spoken.length;
dspEvent(4);
assert.equal(spokenSince(n), 'Nothing to save yet');

/* Loop replays */
mark = writes.length;
cc(LOOP);
assert.equal(last(), 'Nothing to replay yet');
assert.equal(sinceWrites(mark, 'replay').length, 0);
assert.equal(leds.cc58, 0);
dsp.lo = 12; tick();
assert.equal(leds.cc58, 16);
cc(LOOP); cc(LOOP, 0);
assert.deepEqual(sinceWrites(mark, 'replay'), ['1']);
assert.equal(last(), 'Replay');
dsp.lp = 1; tick();
assert.equal(leds.cc58, 124);
assert.equal(headerState, 'PLAY');
cc(LOOP);
assert.deepEqual(sinceWrites(mark, 'replay'), ['1', '0']);
assert.equal(last(), 'Replay stopped');
dsp.lp = 0; tick();
connectDsp();
play(true); play(false);
dsp.tx = 3; tick();
mark = writes.length;
n = spoken.length;
cc(LOOP);
assert.equal(sinceWrites(mark, 'replay').length, 0, 'never while transmitting');
assert.equal(spoken.length, n);
play(true); play(false); dsp.tx = 0; tick();

/* Shift and Loop sends the replay to the node */
const shiftLoop = () => { shift(true); cc(LOOP); cc(LOOP, 0); shift(false); };
now += 60000;
mark = writes.length;
shiftLoop();
assert.deepEqual(sinceWrites(mark, 'replay'), ['2']);
assert.equal(last(), 'Replay on air');
dsp.lp = 1; dsp.tx = 3; tick();
assert.equal(headerState, 'TX', 'the screen shows we are transmitting');
assert.equal(leds.cc58, 124);
n = spoken.length;
cc(LOOP); cc(LOOP, 0); /* plain Loop stops it too */
assert.deepEqual(sinceWrites(mark, 'replay'), ['2', '0']);
assert.equal(spoken.length, n, 'nothing is said over the transmission');
dsp.lp = 0; dsp.tx = 0; now += 60000; tick(); tick();
assert.ok(spokenSince(n).includes('Replay stopped'));
shiftLoop();
dsp.lp = 1; dsp.tx = 3; tick();
shiftLoop(); /* and so does Shift and Loop again */
assert.deepEqual(sinceWrites(mark, 'replay'), ['2', '0', '2', '0']);
dsp.lp = 0; dsp.tx = 0; now += 60000; tick(); tick();
/* talking cuts in: the key is reported as usual, and the DSP drops the replay */
shiftLoop();
dsp.lp = 1; dsp.tx = 3; tick();
play(true); play(false);
assert.ok(keyed() > 0);
play(true); play(false); dsp.lp = 0; dsp.tx = 0; tick();
/* not while transmitting, with nothing to send, or without a connection */
mark = writes.length;
play(true); play(false); dsp.tx = 3; tick();
shiftLoop();
play(true); play(false); dsp.tx = 0; tick();
dsp.lo = 0; tick();
shiftLoop();
assert.equal(last(), 'Nothing to replay yet');
Object.assign(dsp, { lo: 12, ready: 0, link: 0 }); now += 60000; tick();
shiftLoop();
assert.equal(last(), 'Not connected');
assert.equal(sinceWrites(mark, 'replay').length, 0);
cc(LOOP); cc(LOOP, 0); /* listening needs no connection */
assert.deepEqual(sinceWrites(mark, 'replay'), ['1']);
dsp.lp = 0; tick();

/* the screen: settings, knobs, and the same actions */
startRecording();
goto(8);
assert.equal(last(), 'Recording');
click();
assert.equal(last(), 'Recording. Record: off');
turn(1);
assert.equal(last(), 'Save recent: nothing yet');
turn(1);
assert.equal(last(), 'Replay last transmission: none yet');
dsp.ch = 65; dsp.lo = 1; tick();
turn(-1);
assert.equal(last(), 'Save recent: 1 minute 5 seconds held');
mark = writes.length;
click();
assert.equal(sinceWrites(mark, 'capture').length, 1);
turnTo('Recording mode');
assert.equal(last(), 'Recording mode: Continuous');
wheelClick();
assert.match(last(), /^Adjusting Recording mode/);
turn(1);
assert.equal(last(), 'Compressed time');
turn(1); turn(1);
assert.equal(last(), 'One file for each transmission');
wheelClick();
turnTo('Longest pause');
assert.equal(last(), 'Longest pause in compressed time: 0.5 seconds');
turnTo('Record my transmissions');
wheelClick();
assert.equal(last(), 'Record my transmissions: Off');
turnTo('Recent audio kept');
wheelClick(); turn(1); turn(1); turn(1); wheelClick();
assert.equal(last(), 'Recent audio kept for saving: 15 minutes');
turnTo('Longest file');
assert.equal(last(), 'Longest file: 15 minutes');
turnTo('Recording sample rate');
assert.equal(last(), 'Recording sample rate: Match codec');
wheelClick();
assert.equal(last(), 'Recording sample rate: 44.1 kilohertz');
turnTo('Time log');
wheelClick();
assert.equal(last(), 'Time log text file: On');
tick(500);
assert.equal(lastWrite('rec_config').split('|')[1], '2,500,0,15,15,1,1');
assert.deepEqual(settingsNow().rec,
    { mode: 2, pause: 500, mine: 0, buffer: 15, file: 15, full: 1, log: 1 });
touch(0);
assert.equal(last(), 'Recording mode: One file for each transmission');
knob(0, -1);
assert.equal(last(), 'Compressed time');
knob(3, -1); knob(3, -1); knob(3, -1); knob(3, -1); knob(3, -1);
assert.equal(last(), 'Off');
cc(BACK);
tick(500);
dsp.ch = 0; tick();
cc(CAPTURE);
assert.match(last(), /turned off/);
/* the record button works on the keyboard too */
goto(12); click(); turnTo('Call sign'); wheelClick();
mark = writes.length;
cc(REC);
assert.deepEqual(sinceWrites(mark, 'record'), ['1']);
cc(BACK);

/* saved settings come back; nonsense falls back to the defaults */
startRecording({ mode: 1, pause: 2000, mine: 0, buffer: 2, file: 30, full: 1, log: 1 });
assert.equal(lastWrite('rec_config').split('|')[1], '1,2000,0,2,30,1,1');
startRecording({ mode: 9, pause: 7, mine: 'x', buffer: 3, file: null });
assert.equal(lastWrite('rec_config').split('|')[1], '0,500,1,5,15,0,0');
/* an event from before this screen started is not announced */
startRecording();
dsp.rec = 1; dsp.rs = 125; tick();
assert.ok(!/stopped|Saved/.test(spokenSince(0).split('Movestar').pop()));
cc(118); tick(); /* Sample: where am I */
assert.match(spokenSince(0), /Not connected.*\. Recording/);
online();
cc(118); tick();
assert.match(spokenSince(0), /recording, 2 minutes 5 seconds/);

/* ---- reconnecting, announcements and options ------------------------------ */

const OPTIONS = 11; /* on the home menu */
const options = () => { cc(BACK); goHome(); goto(OPTIONS); click(); };
/* Back from anywhere to the home menu, without parking. */
function goHome() {
    for (let i = 0; i < 5 && !last().startsWith('Status'); i++) {
        const before = suspended;
        globalThis.onMidiMessageInternal([0xB0, 43, 127]); /* Quick connect */
        cc(BACK);
        goto(0);
        assert.equal(suspended, before);
    }
}
const wait = (seconds) => { for (let i = 0; i < seconds * 4; i++) tick(250); };
const saved = () => JSON.parse(files[SETTINGS]);
const limitSent = () => configParts(lastWrite('config'))[4];
const lose = (why = 'Connection lost', failed = 1) => {
    Object.assign(dsp, { link: 0, ready: 0, failed: failed, msg: why, ev: dsp.ev + 1 });
    tick();
};
const calling = (node = '506316') => {
    Object.assign(dsp, { link: 1, ready: 0, failed: 0, msg: '', node: node, ev: dsp.ev + 1 });
    tick();
};
const answered = () => {
    Object.assign(dsp, { link: 4, ready: 1, codec: 'ulaw', ev: dsp.ev + 1 });
    tick();
};
const connects = () => writes.filter((w) => w[0] === 'connect').map((w) => w[1]);

/* the options, off to begin with, and the transmit limit */
startAt({ callsign: 'N0CALL' });
assert.equal(limitSent(), '180');
goto(OPTIONS);
assert.equal(last(), 'Options');
click();
assert.equal(last(), 'Options. Transmit time limit: 180 seconds');
click();
assert.equal(last(), 'Adjusting Transmit time limit, 180 seconds. Turn, then click');
for (let k = 0; k < 6; k++) turn(-1);
assert.equal(last(), '30 seconds');
click();
assert.equal(last(), 'Transmit time limit: 30 seconds');
now += 1000;
tick(); tick();
assert.equal(limitSent(), '30');
turn(1);
assert.equal(last(), 'Reconnect a lost connection: Off');
turn(1);
assert.equal(last(), 'Announce nodes and messages: Off');
assert.equal(saved().limit, 0);
startAt({ callsign: 'N0CALL' }, { settings: { limit: 2, reconnect: 1, announce: 1 } });
assert.equal(limitSent(), '90');
startAt({ callsign: 'N0CALL' }, { settings: { limit: 9, reconnect: 'x', announce: 5 } });
assert.equal(limitSent(), '180');
goto(OPTIONS); click(); turn(1);
assert.equal(last(), 'Reconnect a lost connection: Off');

/* off: a lost connection is only reported */
startAt({ callsign: 'N0CALL' });
calling(); answered();
writes.length = 0;
lose();
assert.equal(last(), 'Connection lost');
wait(200);
assert.deepEqual(connects(), []);

/* on: five attempts with growing gaps, spoken once at each end */
const lostWithReconnect = () => {
    startAt({ callsign: 'N0CALL' }, { settings: { reconnect: 1 } });
    calling(); answered();
    writes.length = 0;
    spoken.length = 0;
    lose();
};
lostWithReconnect();
assert.equal(last(), 'Connection lost. Reconnecting in 3 seconds');
tick();
cc(SAMPLE);
assert.match(spoken.join(' | '), /Waiting to reconnect to node 5 0 6 3 1 6/);
cc(BACK);
spoken.length = 0;
const gaps = [];
for (let attempt = 0; attempt < 5; attempt++) {
    let waited = 0;
    const had = connects().length;
    while (connects().length === had && waited < 200) { tick(250); waited += 0.25; }
    gaps.push(Math.round(waited));
    calling();
    lose('Network error');
}
assert.deepEqual(connects(), Array(5).fill('506316'));
assert.ok(gaps[1] >= 9 && gaps[1] <= 11 && gaps[2] >= 29 && gaps[2] <= 31 &&
    gaps[3] >= 59 && gaps[3] <= 61 && gaps[4] >= 119 && gaps[4] <= 121, String(gaps));
assert.deepEqual(spoken.filter((t) => /Connecting|Network|reconnect/i.test(t)),
    ['Could not reconnect to node 5 0 6 3 1 6, N2DYI. Network error']);
wait(200);
assert.equal(connects().length, 5);

/* an attempt that succeeds ends it, and the next loss starts afresh */
lostWithReconnect();
wait(4);
assert.deepEqual(connects(), ['506316']);
calling(); answered();
assert.match(last(), /^Connected to node 5 0 6 3 1 6, N2DYI, mu law$/);
wait(200);
assert.equal(connects().length, 1);
lose();
assert.equal(last(), 'Connection lost. Reconnecting in 3 seconds');

/* a refusal ends the attempts */
lostWithReconnect();
wait(4);
calling();
lose('Login rejected');
assert.equal(last(), 'Could not reconnect to node 5 0 6 3 1 6, N2DYI. Login rejected');
wait(200);
assert.equal(connects().length, 1);

/* not after a hang-up at either end, or a call that never came up */
for (const [why, failed] of [['Disconnected by node', 0], ['Disconnected', 0],
    ['Node refused the connection', 1]]) {
    startAt({ callsign: 'N0CALL' }, { settings: { reconnect: 1 } });
    calling(); answered();
    writes.length = 0;
    lose(why, failed);
    assert.equal(last(), why);
    wait(10);
    assert.deepEqual(connects(), [], why);
}
startAt({ callsign: 'N0CALL' }, { settings: { reconnect: 1 } });
calling();
writes.length = 0;
lose();
wait(10);
assert.deepEqual(connects(), []);

/* Delete cancels; so do connecting elsewhere and switching it off */
lostWithReconnect();
cc(DEL);
assert.equal(last(), 'Reconnect cancelled');
wait(10);
assert.deepEqual(connects(), []);
lostWithReconnect();
cc(UNDO);
tick();
assert.deepEqual(connects(), ['506316']);
wait(10);
assert.equal(connects().length, 1);
lostWithReconnect();
goto(OPTIONS); click(); turn(1); click();
assert.equal(last(), 'Reconnect a lost connection: Off');
wait(10);
assert.deepEqual(connects(), []);

/* it carries on in the background, and is spoken there */
lostWithReconnect();
globalThis.overtakeParked = true;
wait(4);
assert.deepEqual(connects(), ['506316']);
calling(); answered();
assert.match(last(), /^direct:Connected to node/);
globalThis.overtakeParked = false;

/* the first trip to the background warns, once */
startAt({ callsign: 'N0CALL' });
goHome();
cc(BACK);
assert.equal(last(), 'Movestar in background. Opening another tool disconnects it');
globalThis.onResume();
cc(BACK);
assert.equal(last(), 'Movestar in background');
assert.equal(saved().parkTold, 1);

/* announcements: off by default */
const joinAndLeave = (extra) => {
    startAt({ callsign: 'N0CALL' }, { settings: extra });
    Object.assign(server, { links: '0|', message: '' });
    calling(); answered();
    setLinks('T2000');
    tick();
    wait(8);
    spoken.length = 0;
};
const news = () => spoken.filter((t) => / (dis)?connected$|Message/.test(t));
joinAndLeave({});
setLinks('T2000,T506318');
wait(20);
server.message = '1|2000|net starts soon';
dsp.ms++;
wait(5);
assert.deepEqual(news(), []);
/* but it can still be read */
cc(SAMPLE);
turnTo('Message from node 2 0 0 0, WB6NIL: net starts soon');
cc(BACK);

/* on: joins and departures, named when few and counted when many */
joinAndLeave({ announce: 1 });
setLinks('T2000,T506318,TW1AW,CK1ABC');
wait(2);
assert.deepEqual(news(), [], 'gathered first');
wait(3);
assert.deepEqual(news(), ['node 5 0 6 3 1 8, N2DYI and W1AW connected']);
/* not again too soon; a connection still being made is not there yet */
setLinks('T506318,TW1AW,TK1ABC');
wait(4);
assert.equal(news().length, 1);
wait(8);
assert.equal(news()[1], 'K1ABC connected. node 2 0 0 0, WB6NIL disconnected');
setLinks('T1001,T1002,T1003,T1004');
wait(15);
assert.equal(news()[2], '4 nodes connected. 3 nodes disconnected');
/* someone who drops out and is straight back is not news */
setLinks('T1001,T1002,T1003');
tick();
setLinks('T1001,T1002,T1003,T1004');
wait(15);
assert.equal(news().length, 3);
/* a shortened list proves nothing */
setLinks('T1001,R000000');
wait(15);
setLinks('T1001,T1002,T1003,T1004');
wait(15);
assert.equal(news().length, 3);
/* held while transmitting */
dsp.tx = 3;
setLinks('T1001,T1002,T1003');
wait(10);
assert.equal(news().length, 3);
dsp.tx = 0;
wait(2);
assert.equal(news().length, 4);
/* the list a node sends on connecting is not news */
lose('Disconnected', 0);
setLinks('');
tick();
calling('2000'); answered();
setLinks('T506316,T506318,T1001');
wait(15);
assert.equal(news().length, 4);
/* messages, to the node's number or a call sign */
server.message = '2|w1aw|calling k1abc';
dsp.ms++;
wait(2);
assert.equal(news()[4], 'Message from W1AW: calling K1ABC');
globalThis.overtakeParked = true;
server.message = '3|2000|good night';
dsp.ms++;
wait(2);
assert.equal(news()[5], 'direct:Message from node 2 0 0 0, WB6NIL: good night');
globalThis.overtakeParked = false;

/* ---- a walk through every screen, listening -------------------------------- */

startAt({ callsign: 'N0CALL', favorites: '2000 | Hub\n55553 | Parrot', speed_dials: '1=2000' },
    { settings: { reconnect: 1 } });
Object.assign(server, { links: '0|', message: '1|2000|hello', figures: '' });
calling(); answered();
setLinks('T2000,R506318,TW1AW');
dsp.ms++;
wait(1);
const transcript = [];
/* every item of the screen that is open, from the top */
const listen = (where) => {
    for (let i = 0; i < 80; i++) turn(-1);
    turn(1); turn(-1);
    const heard = [last()];
    for (let i = 0; i < 80; i++) {
        const before = spoken.length;
        turn(1);
        if (spoken.length === before) break;
        heard.push(last());
    }
    for (const text of heard) {
        assert.ok(text && text.trim(), where + ': silent item');
        assert.ok(!/\bnode \d{4,7}\b/i.test(text), where + ': node number read whole: ' + text);
        assert.ok(!/[|<>{}]|\bundefined\b/.test(text), where + ': ' + text);
        assert.ok(!/\d ?(dB|ms|kB|MB)\b/.test(text), where + ': unit not spelled out: ' + text);
    }
    transcript.push('## ' + where, ...heard);
};
const visit = (path) => {
    goHome();
    for (const name of path) openItem(name);
    listen(path.join(' > ') || 'Home');
};
for (const path of [[], ['Quick connect'], ['Quick connect', 'Recent'],
    ['Quick connect', 'Favorites'], ['Link'], ['Link', 'Nodes'], ['Link', 'Where am I'],
    ['Link', 'Statistics'], ['Link', 'DTMF keypad'], ['Audio'], ['Audio', 'Microphone'],
    ['Audio', 'Incoming'],
    ['Audio', 'Microphone', 'Equalizer settings'], ['Audio', 'Microphone', 'Compressor settings'],
    ['Audio', 'Incoming', 'Equalizer settings'], ['Audio', 'Incoming', 'Compressor settings'],
    ['Audio', 'Sidetone'], ['Recording'], ['Codecs'], ['Sounds'], ['Options'], ['Account']]) {
    visit(path);
}
goHome(); openItem('Quick connect'); openItem('Favorites'); openItem('node 2 0 0 0');
listen('Node card');
/* every knob says what it is when touched */
goHome();
for (let knob = 0; knob < 8; knob++) {
    const before = spoken.length;
    globalThis.onMidiMessageInternal([0x90, knob, 127]);
    assert.ok(spoken.length > before, 'knob ' + (knob + 1) + ' is silent');
    transcript.push('Knob ' + (knob + 1) + ': ' + last());
}
if (process.env.MV_TRANSCRIPT) writeFileSync(process.env.MV_TRANSCRIPT, transcript.join('\n'));

assert.ok(!spoken.some((t) => /undefined|NaN|null|\[object/.test(t)));
console.log('ok');
