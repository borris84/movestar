/* ---- audio settings ------------------------------------------------------- */

const PROC_SEND_MS = 60; /* knobs turn faster than settings need to travel */
const SAVE_AFTER_MS = 300;

function steps(low, high, step) {
    const out = [];
    for (let v = low; v <= high; v += step) out.push(v);
    return out;
}

function decibels(v) {
    return Math.abs(v) === 1 ? ' decibel' : ' decibels';
}

/* How a value looks and sounds: [screen, speech] */
const FORMAT = {
    onoff: (v) => v ? ['On', 'On'] : ['Off', 'Off'],
    db: (v) => [(v > 0 ? '+' : '') + v + ' dB',
        (v < 0 ? 'minus ' + (-v) : v > 0 ? 'plus ' + v : '0') + decibels(v)],
    cut: (v) => v ? ['-' + v + ' dB', 'minus ' + v + decibels(v)] : ['0 dB', '0 decibels'],
    hz: (v) => v >= 1000 ? [v / 1000 + ' kHz', v / 1000 + ' kilohertz']
        : [v + ' Hz', v + ' hertz'],
    ratio: (v) => [v + ':1', v + ' to 1'],
    ms: (v) => [v + ' ms', v + ' milliseconds'],
    width: (v) => [String(v), String(v)]
};

/* One processing chain, in the order the DSP reads it (see chain.h):
 * key: [default, choices, format, label on screen, label spoken] */
const CHAIN = {
    denoise: [0, [0, 1], 'onoff', 'Denoise', 'Noise removal'],
    gain: [0, steps(-20, 30, 1), 'db', 'Gain', 'Gain'],
    eqOn: [0, [0, 1], 'onoff', 'EQ', 'Equalizer'],
    lf: [120, [60, 80, 100, 120, 150, 200, 250, 300, 400, 500], 'hz', 'Low freq',
        'Low frequency'],
    lg: [0, steps(-15, 15, 1), 'db', 'Low gain', 'Low gain'],
    mf: [1000, [200, 250, 315, 400, 500, 630, 800, 1000, 1250, 1600, 2000, 2500, 3150, 3500],
        'hz', 'Mid freq', 'Middle frequency'],
    mg: [0, steps(-15, 15, 1), 'db', 'Mid gain', 'Middle gain'],
    mq: [1, [0.3, 0.5, 0.7, 1, 1.4, 2, 2.8, 4, 6], 'width', 'Mid Q', 'Middle Q'],
    hf: [3000, [1000, 1500, 2000, 2500, 3000, 3500, 4000, 5000, 6000, 8000], 'hz', 'High freq',
        'High frequency'],
    hg: [0, steps(-15, 15, 1), 'db', 'High gain', 'High gain'],
    compOn: [0, [0, 1], 'onoff', 'Compress', 'Compressor'],
    th: [-20, steps(-50, 0, 2), 'db', 'Threshold', 'Threshold'],
    ratio: [3, [1.5, 2, 2.5, 3, 4, 5, 6, 8, 10, 20], 'ratio', 'Ratio', 'Ratio'],
    att: [10, [1, 2, 5, 10, 15, 20, 30, 50, 100, 200], 'ms', 'Attack', 'Attack'],
    rel: [150, [20, 50, 80, 100, 150, 200, 300, 500, 800, 1000, 2000], 'ms', 'Release',
        'Release'],
    mk: [0, steps(0, 24, 1), 'db', 'Makeup', 'Makeup gain'],
    agcOn: [0, [0, 1], 'onoff', 'Auto gain', 'Automatic gain'],
    agcT: [-18, steps(-30, -8, 1), 'db', 'AGC level', 'Automatic gain level'],
    agcM: [20, steps(0, 30, 2), 'db', 'AGC boost', 'Automatic gain largest boost'],
    limOn: [0, [0, 1], 'onoff', 'Limiter', 'Limiter'],
    lim: [-3, steps(-20, 0, 1), 'db', 'Limit at', 'Limiter ceiling']
};
/* settings outside the chains: key: [default, choices] */
const GENERAL = {
    volume: [0, steps(-40, 12, 1)],
    duck: [12, steps(0, 40, 2)],
    side: [0, [0, 1]],
    sideDb: [-10, steps(-40, 0, 2)],
    duckTx: [1, [0, 1]]
};
/* what the knob for the microphone compressor steps through */
const MIC_COMPRESSION = ['off', -10, -14, -18, -22, -26, -30, -34, -40];

let procRevision = 1;
let lastProcAt = 0;
let saveDueAt = 0;

/* Saved values that are not among the choices fall back to the default. */
function loadAudio(stored) {
    const saved = stored.audio && typeof stored.audio === 'object' ? stored.audio : {};
    const pick = (from, key, spec) =>
        from && spec[1].indexOf(from[key]) >= 0 ? from[key] : spec[0];
    const audio = { tx: {}, rx: {} };
    ['tx', 'rx'].forEach((chain) => Object.keys(CHAIN).forEach((key) => {
        audio[chain][key] = pick(saved[chain], key, CHAIN[key]);
    }));
    Object.keys(GENERAL).forEach((key) => { audio[key] = pick(saved, key, GENERAL[key]); });
    /* before version 0.5 the background cut was only on or off */
    if (saved.duck === undefined && stored.duck === 0) audio.duck = 0;
    return audio;
}

function procString() {
    const a = settings.audio;
    const chain = (c) => Object.keys(CHAIN).map((key) => a[c][key]).join(',');
    return [procRevision, chain('tx'), chain('rx'), a.side + ',' + a.sideDb, a.duckTx]
        .join('|');
}

function sendProc() {
    lastProcAt = Date.now();
    send('proc', procString());
}

/* Called with every status poll: until the DSP has the latest settings. */
function syncAudio() {
    if (num('prc') !== procRevision && Date.now() - lastProcAt >= PROC_SEND_MS) sendProc();
}

function saveSoon() {
    if (!saveDueAt) saveDueAt = Date.now() + SAVE_AFTER_MS;
}

function saveIfDue() {
    if (saveDueAt && Date.now() >= saveDueAt) {
        saveDueAt = 0;
        saveSettings();
    }
}

/* A change travels in "config" (volume, background cut, cues) or "proc". */
function audioChanged(inConfig) {
    saveSoon();
    needsRedraw = true;
    if (inConfig) {
        configRevision++;
        if (Date.now() - lastProcAt >= PROC_SEND_MS) {
            lastProcAt = Date.now();
            send('config', configString());
        }
    } else {
        procRevision++;
        if (Date.now() - lastProcAt >= PROC_SEND_MS) sendProc();
    }
}

/* A parameter a menu item, the wheel or a knob can change:
 * {label, spoken, choices, get(), set(v), format(v), confirm?} */
function param(spec) {
    return spec;
}

function chainParam(chain, key, label, spoken) {
    const c = CHAIN[key];
    return param({
        label: label || c[3],
        spoken: spoken || c[4],
        choices: c[1],
        get: () => settings.audio[chain][key],
        set: (v) => {
            settings.audio[chain][key] = v;
            audioChanged(false);
        },
        format: FORMAT[c[2]]
    });
}

function generalParam(key, label, spoken, format, inConfig) {
    return param({
        label: label,
        spoken: spoken,
        choices: GENERAL[key][1],
        get: () => settings.audio[key],
        set: (v) => {
            settings.audio[key] = v;
            audioChanged(inConfig);
        },
        format: FORMAT[format]
    });
}

const VOLUME = generalParam('volume', 'Volume', 'Volume', 'db', true);
const BACKGROUND_CUT = generalParam('duck', 'Bkgd cut', 'Background volume cut', 'cut', true);
const TALK_QUIET = generalParam('duckTx', 'TX quiet',
    'Silence the node while talking on the speaker', 'onoff', false);
const SIDETONE_LEVEL = generalParam('sideDb', 'Level', 'Sidetone level', 'db', false);
/* turning it on goes through a warning */
const SIDETONE = generalParam('side', 'Sidetone', 'Sidetone', 'onoff', false);

const CUE_LEVEL = param({
    label: 'Cue level',
    spoken: 'Key and end sound level',
    choices: LEVELS.map((v, i) => i),
    get: () => settings.keyLevel,
    set: (i) => {
        settings.keyLevel = i;
        settings.endLevel = i;
        audioChanged(true);
    },
    format: (i) => FORMAT.db(LEVELS[i])
});

const MIC_COMPRESSOR = param({
    label: 'Mic comp',
    spoken: 'Microphone compressor threshold',
    choices: MIC_COMPRESSION,
    get: () => {
        const tx = settings.audio.tx;
        if (!tx.compOn) return 'off';
        /* the nearest step to a threshold set in detail */
        return MIC_COMPRESSION.slice(1).reduce((best, v) =>
            Math.abs(v - tx.th) < Math.abs(best - tx.th) ? v : best);
    },
    set: (v) => {
        const tx = settings.audio.tx;
        tx.compOn = v === 'off' ? 0 : 1;
        if (v !== 'off') tx.th = CHAIN.th[1].indexOf(v) >= 0 ? v : tx.th;
        audioChanged(false);
    },
    format: (v) => v === 'off' ? ['Off', 'Off'] : FORMAT.db(v)
});

/* Knobs on screens without settings of their own. */
const HOME_KNOBS = [VOLUME, chainParam('tx', 'gain', 'Mic gain', 'Microphone gain'),
    SIDETONE_LEVEL, BACKGROUND_CUT, CUE_LEVEL,
    chainParam('tx', 'denoise', 'Mic denoise', 'Microphone noise removal'),
    chainParam('rx', 'denoise', 'RX denoise', 'Incoming noise removal'), MIC_COMPRESSOR];

function paramText(p, spoken) {
    return p.format(p.get())[spoken ? 1 : 0];
}

/* One step up or down. Returns false at either end. */
function stepParam(p, direction) {
    const at = p.choices.indexOf(p.get());
    const to = Math.max(0, Math.min(p.choices.length - 1, at + (direction > 0 ? 1 : -1)));
    if (to === at) return false;
    if (p === SIDETONE && p.choices[to]) {
        confirmSidetone();
        return true;
    }
    p.set(p.choices[to]);
    return true;
}

function knobControls() {
    const own = items().map((i) => i.param).filter((p) => p);
    return own.length ? own : HOME_KNOBS;
}

function knobTouched(knob) {
    const p = knobControls()[knob];
    sayNav(p ? p.spoken + ': ' + paramText(p, true) : 'Knob ' + (knob + 1) + ' not used here');
}

function knobTurned(knob, direction) {
    const p = knobControls()[knob];
    if (!p) return;
    const view = frame().view;
    stepParam(p, direction);
    if (frame().view === view) sayNav(paramText(p, true));
    needsRedraw = true;
}

/* + and - buttons */
function nudgeVolume(direction) {
    stepParam(VOLUME, direction);
    sayNav('Volume ' + paramText(VOLUME, true));
}
