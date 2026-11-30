/* Runs the web page (assembled as the build assembles it) against a small
 * stand-in for the browser, Schwung Manager's settings routes and its remote
 * bridge. It checks behaviour, not looks: those need a real browser. */
import { execFileSync } from 'node:child_process';
import { readFileSync, mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import vm from 'node:vm';
import assert from 'node:assert/strict';

const root = fileURLToPath(new URL('../../', import.meta.url));
const dir = mkdtempSync(join(tmpdir(), 'mvweb-'));
let page;
try {
    execFileSync(join(root, 'scripts/web.sh'), [join(dir, 'web_ui.html')]);
    page = readFileSync(join(dir, 'web_ui.html'), 'utf8');
} finally {
    rmSync(dir, { recursive: true, force: true });
}
const script = /<script>\n([\s\S]*?)<\/script>/.exec(page)[1];
/* The manager's frame is sandboxed without forms, popups or dialogs. */
assert.ok(!/<form[\s>]|addEventListener\('submit'|\b(alert|confirm|prompt)\(/.test(
    page.replace(/<!--[\s\S]*?-->/g, '')));

/* ---- a stand-in DOM ------------------------------------------------------- */

let document;
class Element {
    constructor(tag) {
        Object.assign(this, { tag, attributes: {}, children: [], listeners: {}, parent: null,
            disabled: false, hidden: false, current: '', initial: '' });
        this.classList = { add() {}, remove() {} };
    }
    get textContent() {
        return this.children.map((c) => (typeof c === 'string' ? c : c.textContent)).join('');
    }
    set textContent(t) { this.children = t === '' ? [] : [String(t)]; }
    append(...more) {
        more.forEach((c) => {
            if (typeof c !== 'string') c.parent = this;
            this.children.push(c);
        });
    }
    setAttribute(k, v) { this.attributes[k] = String(v); }
    get dataset() { return { node: this.attributes['data-node'], act: this.attributes['data-act'] }; }
    get value() { return this.current; }
    set value(v) { this.current = String(v); }
    get defaultValue() { return this.initial; }
    set defaultValue(v) { this.initial = this.current = String(v); }
    get all() {
        return this.children.filter((c) => typeof c !== 'string').flatMap((c) => [c, ...c.all]);
    }
    contains(e) { return e === this || this.all.includes(e); }
    closest(tag) { return this.tag === tag ? this : this.parent && this.parent.closest(tag); }
    querySelector(selector) {
        const m = /^(\w*)\[([\w-]+)="([^"]*)"\]$/.exec(selector);
        assert.ok(m, 'selector ' + selector);
        return this.all.find((e) => (!m[1] || e.tag === m[1]) && e.attributes[m[2]] === m[3]) || null;
    }
    addEventListener(type, run) { (this.listeners[type] = this.listeners[type] || []).push(run); }
    fire(type, more) {
        const event = Object.assign({ preventDefault() {} }, more);
        (this.listeners[type] || []).forEach((run) => run(event));
    }
    focus() { document.activeElement = this; }
    get isConnected() { return Object.values(ids).some((e) => e.contains(this)); }
}

let ids, server, intervals, onChange;
const sleep = (ms = 90) => new Promise((r) => setTimeout(r, ms));

const DIRECTORY = [
    '2000|WB6NIL|ASL Hub|Los Angeles, CA', '55553|ASL|Parrot|Everywhere',
    '506316|N0AAA|Newsline|Dallas, TX', '506318|N0BBB|<img src=x onerror=boom()>|Austin, TX',
    '506317|N0CCC|Repeater|Waco, TX'
].join('\n') + '\n';

async function open(start) {
    server = Object.assign({ favorites: '', callsign: 'N0CALL', password: true, writes: [],
        fail: false, directory: DIRECTORY }, start);
    ids = {};
    for (const m of page.matchAll(/<(\w+)[^>]*?\sid="([\w-]+)"[^>]*>/g)) {
        ids[m[2]] = new Element(m[1]);
        ids[m[2]].hidden = /\shidden[\s>]/.test(m[0]);
    }
    document = {
        cookie: 'other=1; csrf_token=t0ken', activeElement: null,
        createElement: (tag) => new Element(tag),
        getElementById: (id) => ids[id] ||
            Object.values(ids).flatMap((e) => e.all).find((e) => e.attributes.id === id) || null,
    };
    intervals = [];
    const reply = (status, body) => ({ ok: status === 200, status,
        json: async () => body, text: async () => body });
    const fetch = async (url, options) => {
        if (url === '/modules/movestar/settings/values') {
            return reply(200, { callsign: server.callsign, favorites: server.favorites,
                password__is_set: server.password });
        }
        if (url === 'state/nodedb.txt') {
            return server.directory ? reply(200, server.directory) : reply(404, '');
        }
        assert.equal(url, '/modules/movestar/settings/set');
        assert.equal(options.method, 'POST');
        assert.equal(options.headers['X-CSRF-Token'], 't0ken');
        if (server.fail) return reply(500, '');
        assert.equal(options.body.get('key'), 'favorites'); /* the only thing it writes */
        server.favorites = options.body.get('value');
        server.writes.push(server.favorites);
        return reply(200, { ok: true });
    };
    const context = vm.createContext({
        document, fetch, URLSearchParams, setTimeout, Date,
        setInterval: (run) => intervals.push(run),
        window: { schwungRemote: { onParamChange: (run) => { onChange = run; } } },
    });
    vm.runInContext(script, context);
    await sleep();
}

const rows = () => ids.favorites.children.filter((li) => li.attributes['data-node']);
const order = () => rows().map((li) => li.attributes['data-node']);
const control = (node, act) => ids.favorites.querySelector('[data-node="' + node + '"]')
    .querySelector('[data-act="' + act + '"]');
const click = async (e) => { if (!e.disabled) { e.focus(); e.fire('click'); } await sleep(); };
const said = () => ids.said.textContent;
const submit = async (button) => { ids[button].fire('click'); await sleep(); };
const add = async (node, name = '') => {
    ids['add-node'].value = node;
    ids['add-name'].value = name;
    await submit('add');
};
const live = (values) => onChange(Object.fromEntries(
    Object.entries(values).map(([k, v]) => ['overtake_dsp:' + k, String(v)])));
/* what a screen reader would read: not the aria-hidden copy of a number */
const read = (e) => typeof e === 'string' ? e
    : e.attributes['aria-hidden'] ? '' : e.children.map(read).join('');

/* ---- loading -------------------------------------------------------------- */
await open({ favorites: '2000 | Hub\n# a note\n506316\n55553 Parrot' });
assert.deepEqual(order(), ['2000', '506316', '55553']);
assert.equal(control('2000', 'name').value, 'Hub');
assert.equal(control('55553', 'name').value, 'Parrot');
assert.equal(control('2000', 'name').attributes['aria-label'], 'Name for 2 0 0 0');
assert.equal(control('2000', 'remove').attributes['aria-label'], 'Remove 2 0 0 0');
assert.ok(control('2000', 'up').disabled && control('55553', 'down').disabled);
assert.ok(read(rows()[0]).includes('2 0 0 0') && !read(rows()[0]).includes('2000'));
assert.ok(rows()[0].textContent.includes('WB6NIL — ASL Hub, Los Angeles, CA'));
assert.equal(ids.account.textContent, '');
assert.equal(server.writes.length, 0); /* looking changes nothing */

/* ---- adding --------------------------------------------------------------- */
await add('12', 'x');
assert.match(said(), /4 to 7 digits/);
await add('2000');
assert.match(said(), /already a favorite/);
assert.equal(server.writes.length, 0);
await add('50 6317', 'Club | night\nnet');
assert.equal(server.favorites,
    '2000 | Hub\n# a note\n506316\n55553 Parrot\n506317 | Club   night net');
assert.equal(said(), 'Added 5 0 6 3 1 7');
assert.equal(ids['add-node'].value, '');

/* Enter does what the button does */
ids['add-node'].value = '2000';
ids['add-name'].fire('keydown', { key: 'a' });
assert.equal(said(), 'Added 5 0 6 3 1 7');
ids['add-node'].fire('keydown', { key: 'Enter' });
await sleep();
assert.match(said(), /already a favorite/);
ids['add-node'].value = '';

/* ---- renaming, moving, removing ------------------------------------------- */
control('506316', 'name').focus();
control('506316', 'name').value = 'News';
control('506316', 'name').fire('change');
await sleep();
assert.ok(server.favorites.includes('506316 | News\n'));
assert.equal(document.activeElement, control('506316', 'name'));
await click(control('506316', 'up'));
assert.deepEqual(order(), ['506316', '2000', '55553', '506317']);
assert.ok(server.favorites.includes('\n# a note\n')); /* other lines stay put */
assert.equal(said(), '5 0 6 3 1 6 moved to place 1');
/* "up" is now unavailable, so focus stays on that favorite */
assert.equal(document.activeElement, control('506316', 'name'));
await click(control('506316', 'down'));
assert.deepEqual(order(), ['2000', '506316', '55553', '506317']);
assert.equal(document.activeElement, control('506316', 'down'));

const transfer = (node) => ({ dataTransfer: { getData: () => node } });
rows()[0].fire('drop', transfer('506317'));
await sleep();
assert.deepEqual(order(), ['506317', '2000', '506316', '55553']);
rows()[1].fire('drop', transfer('not a node'));
await sleep();
assert.deepEqual(order(), ['506317', '2000', '506316', '55553']);

const before = server.favorites;
assert.equal(ids.undo.hidden, true);
await click(control('506316', 'remove'));
assert.deepEqual(order(), ['506317', '2000', '55553']);
assert.equal(ids.undo.hidden, false);
assert.equal(document.activeElement, control('55553', 'name')); /* the next one */
ids.undo.fire('click');
await sleep();
assert.equal(server.favorites, before);
assert.equal(ids.undo.hidden, true);
assert.equal(document.activeElement, control('506316', 'name'));

/* ---- the Move writes the same file ---------------------------------------- */
server.favorites = server.favorites + '\n29999 | From the Move';
await intervals[0]();
await sleep();
assert.equal(order().length, 5);
/* an edit made on a stale screen keeps what the Move added meanwhile */
server.favorites += '\n28888';
await click(control('2000', 'remove'));
assert.ok(server.favorites.includes('28888') && !server.favorites.includes('2000 |'));
/* a name being typed is not overwritten by a refresh */
control('55553', 'name').focus();
control('55553', 'name').value = 'half typ';
server.favorites += '\n27777';
await intervals[0]();
await sleep();
assert.equal(control('55553', 'name').value, 'half typ');
assert.ok(!order().includes('27777'));

/* ---- failures ------------------------------------------------------------- */
server.fail = true;
const kept = server.favorites;
await add('26666');
assert.match(said(), /^Could not save/);
assert.equal(server.favorites, kept);
assert.equal(ids['add-node'].value, '26666'); /* still there to try again */
server.fail = false;
await add('26666');
assert.ok(server.favorites.includes('26666')); /* the queue carries on */
await open({ favorites: '2000 | ' + 'x'.repeat(11990), callsign: '', password: false });
await add('26666');
assert.match(said(), /full/);
assert.equal(server.writes.length, 0);
assert.match(ids.account.textContent, /call sign and password/);

/* ---- searching ------------------------------------------------------------ */
await open({ favorites: '506316' });
ids.query.value = 'tx';
await submit('search');
assert.equal(ids.found.textContent, '3 matches');
const found = () => ids.results.children;
const addButton = (node) => ids.results.querySelector('button[data-node="' + node + '"]');
assert.equal(addButton('506316').textContent, 'Added');
assert.equal(addButton('506316').attributes['aria-disabled'], 'true');
await click(addButton('506316'));
assert.equal(server.writes.length, 0);
await click(addButton('506317'));
assert.equal(server.favorites, '506316\n506317 | N0CCC');
assert.equal(document.activeElement, addButton('506317'));
assert.equal(addButton('506317').textContent, 'Added');
/* the directory is other people's text: shown, never run */
assert.ok(found().some((li) => li.textContent.includes('<img src=x onerror=boom()>')));
assert.ok(!ids.results.all.some((e) => e.tag === 'img'));
ids.query.value = 'zzzz';
await submit('search');
assert.equal(ids.found.textContent, 'No matching nodes');
await open({ directory: null });
ids.query.value = '2000';
await submit('search');
assert.match(ids.found.textContent, /not on the Move yet/);

/* ---- the live view -------------------------------------------------------- */
await open({});
assert.equal(ids.headline.textContent, '');
live({ link: 0, msg: '', node: '', rx: 0, tx: 0, muted: 0, parked: 0, recording: 0, links: '' });
assert.equal(ids.headline.textContent, 'Not connected');
live({ link: 1, node: '506316' });
assert.equal(read(ids.headline), 'Logging in to 5 0 6 3 1 6 N0AAA');
live({ link: 4, ready: 1, node: '506316', codec: 'ulaw', seconds: 125, rx: 1, parked: 1,
    links: 'T506317,R55553,TW1AW,R000000' });
assert.equal(read(ids.headline), 'Connected to 5 0 6 3 1 6 N0AAA');
const details = () => read(ids.details);
assert.ok(details().includes('mu-law') && details().includes('Receiving'));
assert.ok(details().includes('2:05') && details().includes('In the background'));
assert.equal(ids['links-title'].textContent, 'Connected nodes (3 or more)');
assert.ok(read(ids.links).includes('5 0 6 3 1 7') && read(ids.links).includes('monitor only'));
assert.ok(read(ids.links).includes('W1AW'));
/* unchanged, the headline is left alone, so it is not announced again */
const spoken = ids.headline.children;
live({ rx: 0, tx: 1, muted: 1, recording: 1, seconds: 3725 });
assert.equal(ids.headline.children, spoken);
assert.ok(details().includes('Transmitting, muted') && details().includes('1:02:05'));
live({ link: 0, msg: 'Connection lost', seconds: 0, recording: 0, links: '' });
assert.equal(ids.headline.textContent, 'Connection lost');
assert.equal(ids['links-title'].textContent, 'Connected nodes');
assert.equal(read(ids.links), 'None');
onChange({ 'synth:cutoff': '1' }); /* not ours */
assert.equal(ids.headline.textContent, 'Connection lost');

console.log('ok');
