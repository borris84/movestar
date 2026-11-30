/* Runs src/ui.js against a stubbed Schwung host and a pretend DSP. Checks
 * wiring, PTT behaviour and wording; the real host, speech, LEDs and parking are
 * only proven on the device. */
import assert from 'node:assert/strict';
import { readFileSync, writeFileSync, mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const root = new URL('../../', import.meta.url);
const source = readFileSync(new URL('src/ui.js', root), 'utf8');
const plugin = readFileSync(new URL('src/dsp/plugin.c', root), 'utf8');

/* Every status key the UI reads must be one the DSP sends, and every param the
 * UI writes must be one the DSP handles. */
const format = plugin.slice(plugin.indexOf('"link=%d'), plugin.indexOf('(int)s.link'));
const configParts = (v) => v.split('|');
const sent = new Set([...format.replace(/"\s*\n\s*"/g, '').matchAll(/(\w+)=%/g)].map((m) => m[1]));
const read = new Set([
    ...[...source.matchAll(/\bnum\('(\w+)'\)/g)].map((m) => m[1]),
    ...[...source.matchAll(/status\.(\w+)/g)].map((m) => m[1]),
]);
assert.ok(read.size > 5);
for (const key of read) assert.ok(sent.has(key), 'DSP does not send status key ' + key);
const handled = new Set([...plugin.matchAll(/strcmp\(key, "(\w+)"\) == 0/g)].map((m) => m[1]));

/* Schwung keeps these "overtake_dsp:" names for itself: writing "load" or
 * "unload" destroys the running DSP, and "__ready" is answered by the host. */
const RESERVED = ['load', 'unload', '__ready'];
for (const key of RESERVED) assert.ok(!handled.has(key), 'DSP uses reserved param ' + key);

const spoken = [];
const writes = [];
const leds = {};
const files = {};
const DIR = '/data/UserData/schwung/modules/tools/movestar';
const SETTINGS = DIR + '/state/ui-settings.json';
let n_before = 0;
let autoAck = true; /* the pretend DSP acknowledges its settings */
let suspended = 0;
let now = 1000;
let dspUp = true;
const dsp = {};
const resetDsp = () => Object.assign(dsp, {
    link: 0, ready: 0, rx: 0, failed: 0, ev: 0, node: '', msg: '', tx: 0, txs: 0, rel: 0,
    why: 0, parked: 0, codec: '', buf: 80, cfg: 0,
});
resetDsp();

Date.now = () => now;
const hostSet = (k, v) => {
    assert.ok(!RESERVED.includes(k), 'UI writes reserved param "' + k + '"');
    assert.ok(handled.has(k), 'DSP ignores param "' + k + '"');
    writes.push([k, v]);
    if (k === 'config' && autoAck) dsp.cfg = Number(String(v).split('|')[0]);
};
globalThis.__shared = {
    MoveBack: 51, MoveMainButton: 3, MoveMainKnob: 14, MovePlay: 85, MoveDelete: 119,
    MoveShift: 49,
    MovePad1: 68, Black: 0, DarkGrey: 119, Red: 127, Green: 126,
    WhiteLedOff: 0, WhiteLedDim: 16, WhiteLedBright: 124,
    decodeDelta: (v) => (v === 0 ? 0 : v < 64 ? v : v - 128),
    setLED: (n, c) => { leds[n] = c; },
    setButtonLED: (n, c) => { leds['cc' + n] = c; },
    announce: (t) => spoken.push(t),
    drawMenuHeader() {}, drawMenuFooter() {},
    drawMenuList: ({ items, getLabel, getValue }) => items.forEach((i) => {
        assert.equal(typeof getLabel(i), 'string');
        assert.equal(typeof getValue(i), 'string');
    }),
};
Object.assign(globalThis, {
    clear_screen() {}, host_flush_display() {},
    host_send_screenreader: (t) => spoken.push('direct:' + t),
    host_suspend_overtake: () => { suspended++; },
    host_read_file: (p) => (p in files ? files[p] : null),
    host_write_file: (p, text) => { files[p] = text; return true; },
    host_ensure_dir: () => true,
    host_module_set_param: hostSet,
    host_module_set_param_blocking: hostSet,
    host_module_get_param: () => dspUp
        ? Object.entries(dsp).map(([k, v]) => k + '=' + v).join(';') : null,
});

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
const goto = (i) => { for (let k = 0; k < 10; k++) turn(-1); for (let k = 0; k < i; k++) turn(1); };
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
assert.equal(last(), 'Node: 5 0 6 3 1 8');
click();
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
goto(3);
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
goto(3); click();
assert.equal(last(), 'Play PTT: Momentary');
play(true); assert.ok(keyed() > 0); play(false); assert.equal(keyed(), 0);
goto(3); click();
assert.equal(last(), 'Play PTT: Off');
play(true); assert.equal(keyed(), 0); play(false);
goto(4); click();
assert.equal(last(), 'Pad PTT: Latching');
pad(true); pad(false); assert.ok(keyed() > 0); pad(true); pad(false); assert.equal(keyed(), 0);
const stored = () => JSON.parse(files[SETTINGS]);
assert.deepEqual([stored().node, stored().play, stored().pad, stored().duck],
    ['506316', 2, 1, 1]);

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
assert.equal(lastWrite('host_state'), '1,0');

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
assert.equal(lastWrite('host_state'), '0,0');

/* one-touch disconnect */
connectDsp();
pad(true); pad(false);
writes.length = 0;
midi(0xB0, 119, 127);
assert.deepEqual(writes.map((w) => w[0]), ['host_state', 'disconnect']);
assert.equal(writes[0][1], '0,0');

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
assert.deepEqual([duck, cues, codecs], ['0', '1,-10,2,-30', 'ulaw,g722,slin16,opus,adpcm']);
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
goto(5);
click();
assert.match(last(), /^Codecs\..*S lin 16: On, priority 1 of 6/);
click();
assert.equal(last(), 'S lin 16 Off');
assert.equal(enabledList(), 'g722,opus,ulaw,adpcm,gsm');
click();
assert.equal(last(), 'S lin 16 On');
turn(1); turn(1); turn(1); /* mu-law */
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
assert.equal(enabledList(), 'slin16,g722,opus,ulaw,adpcm,gsm');
/* PTT works here too; Back returns home rather than parking */
connectDsp();
pad(true); assert.ok(keyed() > 0); pad(false);
suspended = 0;
back();
assert.equal(suspended, 0);
assert.equal(last(), 'Codecs');

/* the Sounds screen */
goto(6);
click();
assert.match(last(), /^Sounds\. Key sound: Blip/);
click();
assert.equal(last(), 'Key sound: Click');
turn(1); click();
assert.equal(last(), 'Key level: minus 15 decibels');
turn(1); click(); click();
assert.equal(last(), 'End sound: Off');
assert.equal(configParts(lastWrite('config'))[2], '1,-15,2,-20');
turn(1); turn(1); click(); /* Done */
back();
assert.equal(suspended, 1);

/* unreadable or out-of-range settings fall back to the defaults */
for (const bad of ['{', 'null', '{"node":"12","play":9,"pad":"1","duck":-1}',
    '{"codecs":"g722","off":["slin16","g722","opus","ulaw","adpcm","gsm"],"keyLevel":99}',
    '{"codecs":["zzz","gsm","gsm"],"keySound":-1}']) {
    dsp.cfg = 0;
    fresh({ favorites: '506316' }, bad);
    goto(3);
    assert.equal(last(), 'Play PTT: Latching', bad);
    const parts = configParts(lastWrite('config'));
    assert.equal(parts[2], '0,-20,0,-20', bad);
    assert.equal(parts[3].split(',').sort().join(), 'adpcm,g722,gsm,opus,slin16,ulaw', bad);
}

/* every menu item can be read out */
fresh({ favorites: '506316' });
for (let i = 0; i < 10; i++) {
    turn(1);
    assert.ok(!/undefined|NaN/.test(last()), last());
}
console.log('ok');
