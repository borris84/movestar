/* ---- views about the link ------------------------------------------------- */

function plural(n, word) {
    return n + ' ' + word + (n === 1 ? '' : 's');
}

const TALKER_ITEM = {
    key: 'who',
    label: () => 'Talking',
    spokenLabel: 'Who is transmitting',
    value: () => talkerShort(),
    spoken: () => talkerSpoken(),
    click: () => {
        sayNav('Asking');
        askWho((result) => {
            if (result === WHO_DONE) say(talkerSpoken());
            else if (result === WHO_TOO_SOON) say('Asked a moment ago. ' + talkerSpoken());
            else say('Not connected');
        });
    },
    silent: true
};

/* An entry in the node's link list: a node, or someone using an app. */
function linkItem(entry) {
    const mode = LINK_MODES[entry.mode];
    if (/^\d+$/.test(entry.name)) {
        const item = nodeItem(entry.name, { spoken: mode[1] });
        item.key = entry.name;
        item.value = () => isTalking(entry.name) ? 'KEY' : mode[0];
        item.spoken = () => [isTalking(entry.name) ? 'keyed' : '', mode[1]]
            .filter((x) => x).join(', ');
        return item;
    }
    const spoken = ['app user', mode[1]].filter((x) => x).join(', ');
    return {
        key: entry.name,
        user: true,
        label: () => entry.name,
        value: () => mode[0] || 'App',
        name: () => entry.name.toUpperCase(),
        spoken: () => spoken,
        click: () => sayNav(entry.name.toUpperCase() + ', ' + spoken),
        silent: true
    };
}

const NODES_VIEW = {
    keepsPlace: true,
    title: () => plural(links.length, 'node'),
    intro: () => !num('ready') ? 'Not connected.'
        : links.length ? plural(links.length, 'other node') + ' linked.' : 'No other nodes linked.',
    items: () => {
        if (!num('ready')) return [done()];
        const here = nodeItem(status.node, {
            value: 'Here', spoken: 'the node you are connected to'
        });
        here.key = 'here';
        const list = [TALKER_ITEM, here].concat(links.map(linkItem));
        if (linksCut) {
            list.push({
                key: 'cut', label: () => 'List cut short', value: () => '',
                name: () => 'The node shortened this list', click: () => {}
            });
        }
        return list.concat([done()]);
    }
};

/* One line of the statistics: read(figures) gives {short, spoken}. */
function figure(label, spokenLabel, read) {
    return {
        label: () => label,
        spokenLabel: spokenLabel,
        value: () => read(figures).short,
        spoken: () => read(figures).spoken,
        click: () => {}
    };
}

function plain(text, spoken) {
    return { short: String(text), spoken: String(spoken === undefined ? text : spoken) };
}

function count(v) {
    return v === undefined ? plain('-', 'not known') : plain(v);
}

const STATS_ITEMS = [
    figure('Node', 'Connected to', () => num('link') === LINK_IDLE || !status.node
        ? plain('None', 'nothing') : plain(nodeText(status.node), speakNode(status.node))),
    figure('Codec', 'Codec', () => status.codec
        ? plain(codecName(status.codec), codecName(status.codec, true)) : plain('-', 'none')),
    figure('Nodes', 'Other nodes linked', () => plain(links.length)),
    figure('Connected', 'Connected for', (f) => duration(f.secs)),
    figure('Talked', 'You transmitted for', (f) => duration(f.txs)),
    figure('Audio up', 'Audio sent', (f) => amount(f.au)),
    figure('Audio down', 'Audio received', (f) => amount(f.ad)),
    figure('Data up', 'All data sent', (f) => amount(f.wu)),
    figure('Data down', 'All data received', (f) => amount(f.wd)),
    figure('Packets up', 'Packets sent', (f) => count(f.pu)),
    figure('Packets dn', 'Packets received', (f) => count(f.pd)),
    figure('Lost', 'Audio frames lost', (f) => {
        if (f.lost === undefined) return count();
        const total = f.fd + f.lost;
        const share = total ? (100 * f.lost / total).toFixed(1) : '0.0';
        return plain(f.lost + ' ' + share + '%', f.lost + ', ' + share + ' percent');
    }),
    figure('Late', 'Late packets', (f) => count(f.late)),
    figure('Resent', 'Packets sent again', (f) => count(f.rs)),
    figure('Buffer', 'Receive buffer', () => plain(num('buf') + ' ms',
        num('buf') + ' milliseconds')),
    figure('Round trip', 'Round trip time', (f) => f.rtt === undefined || f.rtt < 0
        ? plain('-', 'not measured yet') : plain(f.rtt + ' ms', f.rtt + ' milliseconds')),
    figure('Load', 'Engine load', (f) => f.load === undefined ? count()
        : plain((f.load / 10).toFixed(1) + '%', (f.load / 10).toFixed(1) + ' percent of one core')),
    figure('Longest', 'Longest engine pass', (f) => f.peak === undefined ? count()
        : plain((f.peak / 1000).toFixed(1) + ' ms', (f.peak / 1000).toFixed(1) + ' milliseconds')),
    figure('All up', 'Sent since Movestar started', (f) => amount(f.tu)),
    figure('All down', 'Received since Movestar started', (f) => amount(f.td))
];
const STATS_VIEW = {
    figures: true,
    title: () => 'Statistics',
    intro: () => num('link') === LINK_IDLE ? 'Statistics of the last connection.'
        : 'Statistics.',
    items: () => STATS_ITEMS.concat([done()])
};

/* Everything at a glance, mostly for listening. */
function summary() {
    if (num('link') === LINK_IDLE) {
        const node = recents.length ? recents[0].node : settings.node;
        if (retryPending()) {
            return 'Connection lost. Waiting to reconnect to ' + speakNode(retry.node) +
                (num('rec') ? '. Recording' : '');
        }
        return 'Not connected' + (node ? '. Undo reconnects to ' + speakNode(node) : '') +
            (num('rec') ? '. Recording' : '');
    }
    if (!num('ready')) return 'Connecting to ' + speakNode(status.node);
    return ['Connected to ' + speakNode(status.node) + ', ' + codecName(status.codec, true),
        plural(links.length, 'other node'),
        num('rx') ? 'receiving' : '',
        muted ? 'muted' : '',
        num('rec') ? 'recording, ' + spokenTime(num('rs')) : ''].filter((x) => x).join('. ');
}

function transmitText() {
    return num('tx') !== TX_IDLE ? 'transmitting'
        : 'not transmitting. Play ' + PLAY_MODES[settings.play].toLowerCase() +
            ', pads ' + PAD_MODES[settings.pad].toLowerCase();
}

const WHERE_ITEMS = [
    {
        label: () => 'Now',
        value: () => statusText(),
        spoken: () => '',
        name: () => summary(),
        click: () => {}
    },
    TALKER_ITEM,
    {
        label: () => 'Nodes',
        spokenLabel: 'Connected nodes',
        value: () => String(links.length),
        click: () => openView(NODES_VIEW),
        silent: true
    },
    {
        label: () => 'Audio',
        value: () => muted ? 'Muted' : 'On',
        click: () => setMute(!muted),
        silent: true
    },
    {
        label: () => 'Transmit',
        value: () => num('tx') !== TX_IDLE ? 'On' : 'Off',
        spoken: () => transmitText(),
        click: () => {}
    }
];
const MESSAGE_ITEM = {
    label: () => 'Message',
    value: () => message ? message.text : '',
    spoken: () => '',
    name: () => message ? messageSpoken() : 'No message',
    click: () => {}
};
const WHERE_VIEW = {
    title: () => 'Where am I',
    items: () => WHERE_ITEMS.concat(message ? [MESSAGE_ITEM, done()] : [done()])
};

/* Speaks the summary at once, and who is talking when the answers are in. */
function openWhere() {
    openView(WHERE_VIEW);
    if (!num('ready')) return;
    askWho((result) => {
        if (result === WHO_NOT_CONNECTED) return;
        later = { text: 'Talking: ' + talkerSpoken(), when: () => frame().view === WHERE_VIEW };
    });
}

function dtmfName(digit) {
    return DTMF_NAMES[digit] || digit;
}

const DTMF_ITEMS = DTMF_ORDER.map((digit) => ({
    label: () => digit,
    value: () => '',
    name: () => dtmfName(digit),
    click: () => sendDigit(digit),
    silent: true
})).concat([done()]);
const DTMF_VIEW = {
    keypad: true,
    title: () => 'DTMF ' + dtmfSent.slice(-12),
    intro: () => 'D T M F keypad. ' + (num('ready') ? '' : 'Not connected. ') +
        'Pads are 1 2 3 A, 4 5 6 B, 7 8 9 C, star 0 pound D.',
    footer: ['Click: send', 'Back: done'],
    items: () => DTMF_ITEMS
};

function openDtmf() {
    releaseAll(); /* the pads stop being push to talk */
    dtmfSent = '';
    openView(DTMF_VIEW);
}

const LINK_ITEMS = [
    submenu('Nodes', NODES_VIEW),
    action('Where am I', () => openWhere()),
    submenu('Statistics', STATS_VIEW),
    action('DTMF keypad', () => openDtmf()),
    {
        label: () => 'Mute',
        value: () => muted ? 'On' : 'Off',
        click: () => setMute(!muted),
        silent: true
    },
    action('Reconnect', () => reconnect()),
    done()
];
const LINK_VIEW = {
    title: () => 'Link',
    intro: () => 'Link.',
    items: () => LINK_ITEMS
};
