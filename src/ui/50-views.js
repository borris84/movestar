/* ---- views and menus ------------------------------------------------------ */

/* A view is {title(), items(), intro?(), footer?, node?}. An item is
 * {label(), value(), click(), spoken?(), spokenLabel?, name?(), silent?,
 * move?(step), step?(direction), param?, node?}. Items are rebuilt on every use, so lists follow the
 * data behind them. */
let stack = []; /* [{view, selected}], home at the bottom */

function frame() {
    return stack[stack.length - 1];
}

function items() {
    return frame().view.items();
}

function selectedItem() {
    const list = items();
    const f = frame();
    f.selected = Math.max(0, Math.min(list.length - 1, f.selected));
    return list[f.selected];
}

function describe(item) {
    const value = (item.spoken || item.value)();
    const label = item.name ? item.name() : item.spokenLabel || item.label();
    return value ? label + ': ' + value : label;
}

function openView(view) {
    stack.push({ view: view, selected: 0 });
    needsRedraw = true;
    sayNav((view.intro ? view.intro() + ' ' : '') + describe(selectedItem()));
}

function goBack() {
    if (stack.length > 1) stack.pop();
    needsRedraw = true;
    sayNav(describe(selectedItem()));
}

function goHomeQuiet() {
    stack.length = 1;
    frame().editing = false;
    needsRedraw = true;
}

/* The node a card is open for, or ''. */
function cardNode() {
    return frame().view.node || '';
}

/* The node the user means by Copy or Shift and a step button. */
function contextNode() {
    if (selectedItem().user) return ''; /* a person, not a node */
    return cardNode() || selectedItem().node ||
        (num('link') !== LINK_IDLE ? status.node : '') || settings.node;
}

function action(label, click) {
    return { label: () => label, value: () => '', click: click, silent: true };
}

function done() {
    return action('Done', () => goBack());
}

function submenu(label, view, spokenLabel) {
    return {
        label: () => label,
        spokenLabel: spokenLabel,
        value: () => '>',
        spoken: () => '',
        click: () => openView(view),
        silent: true
    };
}

/* Opens an item to be changed with the wheel; a click or Back closes it. */
function adjust(name) {
    frame().editing = true;
    sayNav('Adjusting ' + name + ', ' + selectedItem().spoken() + '. Turn, then click');
}

/* A setting kept as a place in a list of choices: click, turn either way, click.
 * o: {label, spokenLabel?, key, names, spokenNames?, changed()} */
function choiceItem(o) {
    return {
        label: () => o.label,
        spokenLabel: o.spokenLabel,
        value: () => o.names[settings[o.key]],
        spoken: () => (o.spokenNames || o.names)[settings[o.key]],
        click: () => adjust(o.spokenLabel || o.label),
        step: (direction) => {
            const to = Math.max(0, Math.min(o.names.length - 1, settings[o.key] + direction));
            if (to === settings[o.key]) return;
            settings[o.key] = to;
            o.changed();
        },
        silent: true
    };
}

/* A node in a list: click opens its card. */
function nodeItem(node, options) {
    const o = options || {};
    return {
        node: node,
        label: () => o.label || nodeText(node),
        value: () => o.value || '',
        name: () => speakNode(node),
        spoken: () => o.spoken || '',
        click: () => openCard(node),
        move: o.move,
        silent: true
    };
}

/* ---- node card ------------------------------------------------------------ */

function nodeCard(node) {
    return {
        node: node,
        title: () => nodeText(node),
        intro: () => speakNode(node) + '.',
        items: () => {
            const linked = num('link') !== LINK_IDLE && status.node === node;
            const found = directoryFind(node);
            const about = found ? [found.desc, found.where].filter((x) => x).join(', ') : '';
            const steps = stepsOf(node);
            const list = [
                action(linked ? 'Disconnect' : 'Connect',
                    () => linked ? disconnect() : connectTo(node)),
                {
                    label: () => 'About',
                    value: () => about || '-',
                    spoken: () => about || (found ? 'no description' : 'not in the directory'),
                    click: () => {}
                },
                {
                    label: () => 'App logins',
                    value: () => STATS_TEXT[statsState(node)][0],
                    spoken: () => STATS_TEXT[statsState(node)][1],
                    click: () => checkNode(node, true),
                    silent: true
                },
                {
                    label: () => 'Favorite',
                    value: () => isFavorite(node) ? 'Yes' : 'No',
                    click: () => isFavorite(node) ? removeFavorite(node) : addFavorite(node),
                    silent: true
                }
            ];
            if (isFavorite(node)) {
                list.push({
                    label: () => 'Rename',
                    value: () => labelFor(node) || '-',
                    spoken: () => labelFor(node) || 'no name',
                    click: () => enterName(node),
                    silent: true
                });
            }
            list.push({
                label: () => 'Step',
                spokenLabel: 'Step button',
                value: () => steps.join(',') || 'None',
                spoken: () => steps.join(' and ') || 'none',
                click: () => sayNav('Hold Shift and press a step button to save or clear'),
                silent: true
            });
            list.push(done());
            return list;
        }
    };
}

function openCard(node) {
    checkNode(node, false);
    openView(nodeCard(node));
}

/* ---- quick connect -------------------------------------------------------- */

const RECENT_VIEW = {
    title: () => 'Recent',
    intro: () => recents.length ? 'Recent nodes.' : 'No recent nodes yet.',
    items: () => recents.map((r) => {
        const when = ago(r.t);
        return nodeItem(r.node, { value: when.short, spoken: when.spoken });
    }).concat([done()])
};

const FAVORITES_VIEW = {
    title: () => 'Favorites',
    intro: () => favorites.length ? 'Favorites. Hold Shift and turn to reorder.'
        : 'No favorites yet.',
    footer: ['Shift+Jog: move', 'Back: back'],
    items: () => favorites.map((f, i) => nodeItem(f.node, {
        label: f.label ? f.node + ' ' + f.label : '',
        move: (step) => {
            const to = moveFavorite(i, step);
            if (to === i) return;
            frame().selected = to;
            sayNav(speakNode(f.node) + ', position ' + (to + 1));
        }
    })).concat([action('Add node', () => enterFavorite()), done()])
};

function resultsView(found) {
    return {
        results: true,
        title: () => found.total + ' found',
        intro: () => found.total > found.nodes.length
            ? 'First ' + found.nodes.length + ' of ' + found.total + ' nodes.'
            : found.total + (found.total === 1 ? ' node.' : ' nodes.'),
        items: () => found.nodes.map((n) => nodeItem(n.node, {
            spoken: [n.desc, n.where].filter((x) => x).join(', ')
        })).concat([action('Search again', () => startSearch()), done()])
    };
}

const NODE_NUMBER = /^[1-9]\d{3,6}$/;

function enterNode(intro, use) {
    entryOpen({
        title: 'Node number',
        intro: intro,
        number: true,
        max: 7,
        done: (text) => {
            if (!NODE_NUMBER.test(text)) {
                sayNav('A node number has 4 to 7 digits');
                return false;
            }
            use(text);
        }
    });
}

function enterFavorite() {
    enterNode('Favorite to add. Enter a node number, then click.', (node) => addFavorite(node));
}

function enterName(node) {
    entryOpen({
        title: 'Name',
        intro: 'Name for ' + speakNode(node) + '. Type it, then click.',
        text: labelFor(node),
        max: 40,
        done: (text) => renameFavorite(node, text)
    });
}

function startSearch() {
    if (!directory.text) {
        requestDirectory(false);
        sayNav('The node directory is not downloaded yet. Try again shortly');
        return;
    }
    entryOpen({
        title: 'Search',
        intro: 'Search. Type a call sign, node number or place, then click.',
        max: 30,
        done: (text) => {
            if (text.trim().length < 2) {
                sayNav('Type at least 2 characters');
                return false;
            }
            const found = directorySearch(text, 50);
            if (!found.total) {
                sayNav('Nothing found');
                return false;
            }
            if (frame().view.results) stack.pop();
            openView(resultsView(found));
        }
    });
}

const QUICK_ITEMS = [
    submenu('Recent', RECENT_VIEW),
    submenu('Favorites', FAVORITES_VIEW),
    action('Enter node', () => enterNode('Enter a node number, then click.',
        (node) => connectTo(node))),
    action('Search', () => startSearch()),
    done()
];
const QUICK_VIEW = {
    title: () => 'Quick connect',
    intro: () => 'Quick connect.',
    items: () => QUICK_ITEMS
};

/* ---- account -------------------------------------------------------------- */

function passwordSaved() {
    return typeof host_file_exists === 'function' && !!host_file_exists(PASSWORD_PATH);
}

function enterCallsign() {
    entryOpen({
        title: 'Call sign',
        intro: 'Call sign. Type it, then click.',
        text: String(config.callsign || '').toUpperCase(),
        caps: true,
        max: 15,
        done: (text) => {
            const call = text.trim().toUpperCase();
            if (!/^[A-Z0-9]{3,15}$/.test(call)) {
                sayNav('A call sign is at least 3 letters and numbers');
                return false;
            }
            saveConfig({ callsign: call }, 'Call sign saved, ' + call);
        }
    });
}

function typePassword() {
    entryOpen({
        title: 'Password',
        intro: 'AllStarLink password. Type it, then click.',
        secret: true,
        exactCase: true,
        max: 64,
        done: (text) => {
            if (!text) {
                say('Password unchanged');
                return;
            }
            request('password', text, (result) =>
                say(result === STORE_OK ? 'Password saved' : 'The password could not be saved'));
        }
    });
}

/* The host writes everything the screen reader says to its debug log. */
const LOG_WARNING_VIEW = {
    title: () => 'Debug log is on',
    intro: () => 'Warning. Schwung debug logging is on, so everything spoken is written to ' +
        'its log file, including each password character. To type it anyway, turn once ' +
        'and click.',
    items: () => [
        done(),
        action('Type anyway', () => {
            stack.pop();
            typePassword();
        })
    ]
};

function enterPassword() {
    if (typeof host_file_exists === 'function' && host_file_exists(DEBUG_LOG_FLAG)) {
        openView(LOG_WARNING_VIEW);
    } else {
        typePassword();
    }
}

const ACCOUNT_ITEMS = [
    {
        label: () => 'Call sign',
        value: () => config.callsign || 'Not set',
        spoken: () => config.callsign ? String(config.callsign).toUpperCase() : 'not set',
        click: () => enterCallsign(),
        silent: true
    },
    {
        label: () => 'Password',
        value: () => passwordSaved() ? 'Saved' : 'Not set',
        click: () => enterPassword(),
        silent: true
    },
    {
        label: () => 'Directory',
        spokenLabel: 'Node directory',
        value: () => pending.directory ? 'Loading'
            : directory.count ? String(directory.count) : 'None',
        spoken: () => pending.directory ? 'downloading'
            : directory.count ? directory.count + ' nodes. Click to update'
                : 'not downloaded. Click to download',
        click: () => requestDirectory(true),
        silent: true
    },
    done()
];
const ACCOUNT_VIEW = {
    title: () => 'Account',
    intro: () => 'Account.',
    items: () => ACCOUNT_ITEMS
};

/* ---- codecs and sounds ---------------------------------------------------- */

const NEXT_TIME = ' Applies at the next connection';

function codecItem(index) {
    const key = () => settings.codecs[index];
    return {
        label: () => (index + 1) + ' ' + codecName(key()),
        value: () => enabled(key()) ? 'On' : 'Off',
        spoken: () => (enabled(key()) ? 'On' : 'Off') + ', priority ' + (index + 1) +
            ' of ' + settings.codecs.length,
        name: () => codecName(key(), true),
        move: (step) => moveCodec(index, step),
        click: () => {
            const codec = key();
            if (!enabled(codec)) {
                settings.off.splice(settings.off.indexOf(codec), 1);
            } else if (settings.codecs.filter(enabled).length > 1) {
                settings.off.push(codec);
            } else {
                sayNav('At least one codec must stay on');
                return;
            }
            reconfigure();
            sayNav(codecName(codec, true) + ' ' + (enabled(codec) ? 'On' : 'Off') +
                (num('link') === LINK_IDLE ? '' : '.' + NEXT_TIME));
        },
        silent: true
    };
}

function moveCodec(index, step) {
    const to = index + step;
    if (to < 0 || to >= settings.codecs.length) return;
    const c = settings.codecs;
    const moved = c[index];
    c[index] = c[to];
    c[to] = moved;
    frame().selected = to;
    reconfigure();
    sayNav(codecName(moved, true) + ', priority ' + (to + 1));
}

const CODEC_ITEMS = DEFAULT_ORDER.map((c, i) => codecItem(i)).concat([
    action('Default order', () => {
        settings.codecs = DEFAULT_ORDER.slice();
        settings.off = DEFAULT_OFF.slice();
        reconfigure();
        sayNav('Default order. S lin 16, G 7 22 and Opus off');
    }),
    done()
]);
const CODEC_VIEW = {
    title: () => 'Codecs',
    intro: () => 'Codecs. Click turns one on or off. Hold Shift and turn to change priority.',
    footer: ['Shift+Jog: move', 'Back: done'],
    items: () => CODEC_ITEMS
};

/* A sound or level the DSP uses. */
function soundItem(label, key, names, spokenNames) {
    return choiceItem({ label: label, key: key, names: names, spokenNames: spokenNames,
        changed: () => audioChanged(true) });
}

const LEVEL_NAMES = LEVELS.map((v) => v + ' dB');
const LEVEL_SPOKEN = LEVELS.map((v) => 'minus ' + (-v) + ' decibels');
const SOUND_ITEMS = [
    soundItem('Key sound', 'keySound', KEY_SOUNDS),
    soundItem('Key level', 'keyLevel', LEVEL_NAMES, LEVEL_SPOKEN),
    soundItem('End sound', 'endSound', END_SOUNDS),
    soundItem('End level', 'endLevel', LEVEL_NAMES, LEVEL_SPOKEN),
    done()
];
const SOUND_VIEW = {
    title: () => 'Sounds',
    intro: () => 'Sounds.',
    footer: ['Click: change', 'Back: done'],
    items: () => SOUND_ITEMS
};

/* ---- options -------------------------------------------------------------- */

function onOff(label, spokenLabel, key, changed) {
    return {
        label: () => label,
        spokenLabel: spokenLabel,
        value: () => settings[key] ? 'On' : 'Off',
        click: () => {
            settings[key] = settings[key] ? 0 : 1;
            saveSettings();
            changed();
        }
    };
}

const OPTION_ITEMS = [
    choiceItem({
        label: 'Time limit',
        spokenLabel: 'Transmit time limit',
        key: 'limit',
        names: TIME_LIMITS.map((v) => v + ' s'),
        spokenNames: TIME_LIMITS.map((v) => v + ' seconds'),
        changed: () => audioChanged(true)
    }),
    onOff('Reconnect', 'Reconnect a lost connection', 'reconnect', () => cancelRetry()),
    onOff('Announce', 'Announce nodes and messages', 'announce', () => resetAnnouncements()),
    done()
];
const OPTION_VIEW = {
    title: () => 'Options',
    intro: () => 'Options.',
    footer: ['Click: change', 'Back: done'],
    items: () => OPTION_ITEMS
};

/* ---- home ----------------------------------------------------------------- */

/* The node that Connect calls: click, turn either way, click. The choices are
 * taken at the first click, so that the one it started on can be returned to. */
function nodeChooser() {
    let choices = [];
    return {
        label: () => 'Node',
        value: () => settings.node ? nodeText(settings.node) : 'None',
        spoken: () => settings.node ? speakNode(settings.node).replace(/^node /, '')
            : 'none. Choose Quick connect',
        click: () => {
            choices = nodeChoices();
            if (choices.length < 2) {
                sayNav(describe(selectedItem()));
                return;
            }
            adjust('node');
        },
        step: (direction) => {
            const at = choices.indexOf(settings.node);
            const to = Math.max(0, Math.min(choices.length - 1, at + direction));
            if (to === at) return;
            settings.node = choices[to];
            saveSoon();
        },
        silent: true
    };
}

/* A new talk mode lets go of whatever the old one was holding. */
function pttItem(label, key, modes) {
    return choiceItem({ label: label, key: key, names: modes, changed: () => {
        releaseAll();
        saveSoon();
    } });
}

const HOME_ITEMS = [
    {
        label: () => 'Status',
        value: () => statusText(),
        spoken: () => statusText() +
            (num('ready') ? ', ' + codecName(status.codec, true) : '') +
            (num('link') === LINK_IDLE || !status.node ? '' : ', ' + speakNode(status.node)),
        click: () => {}
    },
    nodeChooser(),
    {
        label: () => num('link') === LINK_IDLE ? 'Connect' : 'Disconnect',
        value: () => '',
        click: () => num('link') === LINK_IDLE ? connect() : disconnect(),
        silent: true
    },
    submenu('Quick connect', QUICK_VIEW),
    submenu('Link', LINK_VIEW),
    pttItem('Play PTT', 'play', PLAY_MODES),
    pttItem('Pad PTT', 'pad', PAD_MODES),
    submenu('Audio', AUDIO_VIEW),
    submenu('Recording', RECORD_VIEW),
    submenu('Codecs', CODEC_VIEW),
    submenu('Sounds', SOUND_VIEW),
    submenu('Options', OPTION_VIEW),
    submenu('Account', ACCOUNT_VIEW),
    {
        label: () => 'Background',
        spokenLabel: 'Run in background',
        value: () => '',
        click: () => park(),
        silent: true
    }
];
const HOME_VIEW = {
    title: () => 'Movestar',
    footer: ['Del: disc', 'Back: bkgd'],
    items: () => HOME_ITEMS
};
