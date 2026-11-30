/* ---- text and number entry ------------------------------------------------ */

/* Schwung's keyboard reads the whole text back after every key (and with it a
 * password), so Movestar has its own: every character is spoken as it is typed,
 * and deleting or moving says which character is concerned.
 *
 * Pads type. The wheel also picks any character, and clicking it inserts that
 * one; "Done" is where the wheel rests after typing on the pads, so a click
 * then finishes. Back cancels. */
const ENTRY_PAGES = ['abcdefghijklmnopqrstuvwxyz', '1234567890.-_@!#$%&*+=?/',
    '"\'(),:;<>[\\]^`{|}~'];
const PAGE_NAMES = ['letters', 'numbers and symbols', 'more symbols'];
const SYMBOL_NAMES = {
    ' ': 'space', '.': 'period', '-': 'dash', '_': 'underscore', '@': 'at sign',
    '!': 'exclamation mark', '#': 'number sign', '$': 'dollar', '%': 'percent',
    '&': 'ampersand', '*': 'star', '+': 'plus', '=': 'equals', '?': 'question mark',
    '/': 'slash', '"': 'double quote', '\'': 'apostrophe', '(': 'left parenthesis',
    ')': 'right parenthesis', ',': 'comma', ':': 'colon', ';': 'semicolon',
    '<': 'less than', '>': 'greater than', '[': 'left bracket', '\\': 'backslash',
    ']': 'right bracket', '^': 'caret', '`': 'back quote', '{': 'left brace',
    '|': 'vertical bar', '}': 'right brace', '~': 'tilde'
};
/* Pads are notes 68 (bottom left) to 99 (top right). */
const KEYPAD = {
    92: '1', 93: '2', 94: '3', 84: '4', 85: '5', 86: '6',
    76: '7', 77: '8', 78: '9', 68: 'delete', 69: '0', 70: 'done'
};
const BOTTOM_KEYS = { 3: 'case', 4: 'page', 5: 'space', 6: 'delete', 7: 'done' };
const PAD_COLORS = {
    done: Green, delete: Red, space: Blue, page: Purple, case: AzureBlue, char: White
};

let entry = null; /* the open entry, or null */

/* options: title, intro, number, text, caps, secret, exactCase, max, done(text).
 * done returns false to keep the entry open. */
function entryOpen(options) {
    releaseAll(); /* never on the air while typing: speech would be silenced */
    entry = Object.assign({ number: false, caps: false, secret: false, exactCase: false,
        max: 40 }, options);
    entry.buffer = String(options.text || '').slice(0, entry.max);
    entry.cursor = entry.buffer.length;
    entry.page = 0;
    entry.pick = 0;
    entry.typed = -1; /* the one character a password shows */
    entryLeds();
    needsRedraw = true;
    say(entry.intro + (entry.buffer && !entry.secret ? ' Now: ' + spellOut(entry.buffer) : ''));
}

function entryClose() {
    if (!entry) return;
    entry = null;
    for (let note = 68; note <= 99; note++) setLED(note, Black, true);
    needsRedraw = true;
}

/* "capital W" only where it matters, as in a password. */
function charName(c) {
    if (SYMBOL_NAMES[c]) return SYMBOL_NAMES[c];
    if (entry && entry.exactCase && c >= 'A' && c <= 'Z') return 'capital ' + c;
    return c;
}

function spellOut(text) {
    return String(text).split('').map(charName).join(' ');
}

function cased(c) {
    return entry.caps ? c.toUpperCase() : c;
}

function entryRing() {
    if (entry.number) return ['done', '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', 'delete'];
    return ['done'].concat(ENTRY_PAGES.join('').split('').map(cased),
        ['space', 'delete', 'case']);
}

function keyName(key) {
    if (key === 'done') return 'Done';
    if (key === 'case') return entry.caps ? 'capitals on' : 'capitals off';
    return key.length === 1 ? charName(key) : key;
}

/* What a pad does on the current page, or null. */
function padKey(note) {
    if (note < 68 || note > 99) return null;
    if (entry.number) return KEYPAD[note] || null;
    const column = (note - 68) % 8;
    const row = Math.floor((note - 68) / 8);
    const index = (3 - row) * 8 + column; /* reading order from the top left */
    const chars = ENTRY_PAGES[entry.page];
    if (row === 0 && BOTTOM_KEYS[column]) return BOTTOM_KEYS[column];
    return index < chars.length ? cased(chars[index]) : null;
}

function entryLeds() {
    for (let note = 68; note <= 99; note++) {
        const key = padKey(note);
        setLED(note, key === null ? Black : PAD_COLORS[key] || PAD_COLORS.char, true);
    }
}

function entryInsert(c) {
    if (entry.buffer.length >= entry.max) {
        sayNav('Full');
        return;
    }
    if (entry.number && !/^\d$/.test(c)) return;
    entry.buffer = entry.buffer.slice(0, entry.cursor) + c + entry.buffer.slice(entry.cursor);
    entry.typed = entry.cursor;
    entry.cursor++;
    sayNav(charName(c));
}

function entryDelete() {
    if (!entry.cursor) {
        sayNav('Nothing to delete');
        return;
    }
    const gone = entry.buffer[entry.cursor - 1];
    entry.buffer = entry.buffer.slice(0, entry.cursor - 1) + entry.buffer.slice(entry.cursor);
    entry.cursor--;
    entry.typed = -1;
    sayNav('deleted ' + charName(gone));
}

function entryMove(step) {
    entry.cursor = Math.max(0, Math.min(entry.buffer.length, entry.cursor + step));
    entry.typed = -1;
    if (!entry.cursor) sayNav('cursor at start');
    else {
        sayNav((entry.cursor === entry.buffer.length ? 'cursor at end, after ' : 'cursor after ') +
            charName(entry.buffer[entry.cursor - 1]));
    }
}

function entryCase() {
    if (entry.number) return;
    entry.caps = !entry.caps;
    sayNav(entry.caps ? 'capitals' : 'lower case');
}

function entryConfirm() {
    const current = entry;
    const text = current.buffer;
    /* done may open another entry or view, or refuse the text */
    entry = null;
    if (current.done(text) === false) {
        entry = current;
        entryLeds();
    } else if (!entry) {
        entry = current;
        entryClose();
    }
    needsRedraw = true;
}

function entryAct(key) {
    if (key === 'done') entryConfirm();
    else if (key === 'delete') entryDelete();
    else if (key === 'case') {
        entryCase();
        entryLeds();
    } else if (key === 'page') {
        entry.page = (entry.page + 1) % ENTRY_PAGES.length;
        entryLeds();
        sayNav(PAGE_NAMES[entry.page]);
    } else entryInsert(key === 'space' ? ' ' : key);
}

/* Every input while an entry is open comes here. */
function entryMidi(data) {
    const type = data[0] & 0xF0;
    if (type === 0x90 || type === 0x80) {
        const key = type === 0x90 && data[2] > 0 ? padKey(data[1]) : null;
        if (key !== null) {
            entry.pick = 0;
            entryAct(key);
            needsRedraw = true;
        }
        return;
    }
    if (type !== 0xB0) return;
    const cc = data[1];
    const value = data[2];
    if (cc === MoveMainKnob) {
        const delta = decodeDelta(value);
        if (!delta) return;
        const ring = entryRing();
        entry.pick = Math.max(0, Math.min(ring.length - 1, entry.pick + (delta > 0 ? 1 : -1)));
        sayNav(keyName(ring[entry.pick]));
    } else if (!(value > 0)) {
        return;
    } else if (cc === MoveMainButton) {
        entryAct(entryRing()[entry.pick]);
    } else if (cc === MoveDelete) {
        entry.pick = 0;
        entryDelete();
    } else if (cc === MoveLeft) {
        entryMove(-1);
    } else if (cc === MoveRight) {
        entryMove(1);
    } else if (cc === MoveShift) {
        entryCase();
        entryLeds();
    } else if (cc === MoveBack) {
        entryClose();
        sayNav('Cancelled. ' + describe(selectedItem()));
        return;
    }
    needsRedraw = true;
}

function entryDraw() {
    const shown = entry.secret
        ? entry.buffer.split('').map((c, i) => i === entry.typed ? c : '*').join('')
        : entry.buffer;
    const withCursor = shown.slice(0, entry.cursor) + '_' + shown.slice(entry.cursor);
    const start = Math.max(0, Math.min(entry.cursor - 10, withCursor.length - 20));
    clear_screen();
    drawMenuHeader(entry.title, entry.number ? '' : entry.caps ? 'ABC' : 'abc');
    print(2, 22, withCursor.slice(start, start + 20), 1);
    const key = entryRing()[entry.pick];
    print(2, 38, 'Wheel: ' + (key.length === 1 ? key : keyName(key)), 1);
    drawMenuFooter(['Back: cancel', 'Click: ok']);
    host_flush_display();
    needsRedraw = false;
}
