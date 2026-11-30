/* ---- audio screens -------------------------------------------------------- */

/* A menu item for a parameter. On/off ones flip on a click; others open for
 * adjusting with the wheel, and a second click or Back closes them. */
function valueItem(p) {
    const toggles = p.choices.length === 2;
    return {
        param: p,
        label: () => p.label,
        spokenLabel: p.spoken,
        value: () => paramText(p, false),
        spoken: () => paramText(p, true),
        click: () => {
            if (toggles) {
                const view = frame().view;
                stepParam(p, p.get() === p.choices[0] ? 1 : -1);
                if (frame().view === view) sayNav(p.spoken + ': ' + paramText(p, true));
            } else {
                frame().editing = true;
                sayNav('Adjusting ' + p.spoken + ', ' + paramText(p, true) +
                    '. Turn, then click');
            }
        },
        silent: true
    };
}

function resetChain(chain, what) {
    Object.keys(CHAIN).forEach((key) => { settings.audio[chain][key] = CHAIN[key][0]; });
    audioChanged(false);
    sayNav(what + ' processing reset, all off');
}

function audioView(title, intro, list) {
    const entries = list.concat([done()]);
    return {
        title: () => title,
        intro: () => intro,
        footer: ['Click: change', 'Back: back'],
        items: () => entries
    };
}

function eqView(chain, title, intro) {
    const keys = ['lf', 'lg', 'mf', 'mg', 'mq', 'hf', 'hg'];
    return audioView(title, intro, keys.map((k) => valueItem(chainParam(chain, k))).concat([
        action('Make flat', () => {
            ['lg', 'mg', 'hg'].forEach((k) => { settings.audio[chain][k] = 0; });
            audioChanged(false);
            sayNav('Equalizer flat');
        })
    ]));
}

function compView(chain, title, intro) {
    const keys = ['th', 'ratio', 'att', 'rel', 'mk'];
    return audioView(title, intro, keys.map((k) => valueItem(chainParam(chain, k))));
}

const MIC_EQ_VIEW = eqView('tx', 'Mic EQ', 'Microphone equalizer.');
const MIC_COMP_VIEW = compView('tx', 'Mic comp', 'Microphone compressor.');
const RX_EQ_VIEW = eqView('rx', 'RX EQ', 'Incoming equalizer.');
const RX_COMP_VIEW = compView('rx', 'RX comp', 'Incoming compressor.');

const MIC_VIEW = audioView('Microphone',
    'Microphone processing. The limiter is always on.', [
        valueItem(chainParam('tx', 'denoise')),
        valueItem(chainParam('tx', 'gain', 'Mic gain', 'Microphone gain')),
        valueItem(chainParam('tx', 'eqOn')),
        submenu('EQ settings', MIC_EQ_VIEW, 'Equalizer settings'),
        valueItem(chainParam('tx', 'compOn')),
        submenu('Comp settings', MIC_COMP_VIEW, 'Compressor settings'),
        action('Reset', () => resetChain('tx', 'Microphone'))
    ]);

const RX_VIEW = audioView('Incoming', 'Incoming audio processing.', [
    valueItem(chainParam('rx', 'denoise')),
    valueItem(chainParam('rx', 'agcOn')),
    valueItem(chainParam('rx', 'agcT')),
    valueItem(chainParam('rx', 'agcM')),
    valueItem(chainParam('rx', 'gain')),
    valueItem(chainParam('rx', 'eqOn')),
    submenu('EQ settings', RX_EQ_VIEW, 'Equalizer settings'),
    valueItem(chainParam('rx', 'compOn')),
    submenu('Comp settings', RX_COMP_VIEW, 'Compressor settings'),
    valueItem(chainParam('rx', 'limOn')),
    valueItem(chainParam('rx', 'lim')),
    action('Reset', () => resetChain('rx', 'Incoming'))
]);

function sidetoneState() {
    if (!settings.audio.side) return ['Off', 'off'];
    return speakerInUse() ? ['Muted', 'muted while the built-in speaker is in use']
        : ['Ready', 'heard while you talk'];
}

const SIDETONE_VIEW = audioView('Sidetone', 'Sidetone: hear yourself while talking.', [
    valueItem(SIDETONE),
    valueItem(SIDETONE_LEVEL),
    {
        label: () => 'Now',
        spokenLabel: 'Sidetone is',
        value: () => sidetoneState()[0],
        spoken: () => sidetoneState()[1],
        click: () => {}
    }
]);

const SIDETONE_WARNING_VIEW = {
    title: () => 'Feedback risk',
    intro: () => 'Warning. Sidetone plays your microphone back to you while you talk. It is ' +
        'muted while the built-in speaker is in use, but speakers on the output socket can ' +
        'feed back. To turn it on, turn once and click.',
    items: () => [
        done(),
        action('Turn on', () => {
            stack.pop();
            SIDETONE.set(1);
            sayNav('Sidetone on, ' + sidetoneState()[1]);
        })
    ]
};

function confirmSidetone() {
    if (frame().view !== SIDETONE_WARNING_VIEW) openView(SIDETONE_WARNING_VIEW);
}

const AUDIO_VIEW = audioView('Audio', 'Audio.', [
    valueItem(VOLUME),
    submenu('Microphone', MIC_VIEW),
    submenu('Incoming', RX_VIEW),
    submenu('Sidetone', SIDETONE_VIEW),
    valueItem(TALK_QUIET),
    valueItem(BACKGROUND_CUT)
]);
