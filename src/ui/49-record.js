/* ---- recording ------------------------------------------------------------ */

/* status.rr: what the recorder last did (mv_rec_event_t) */
const REC_STARTED = 1, REC_STOPPED = 2, REC_SAVED = 3, REC_EMPTY = 4, REC_FULL = 5,
    REC_FAILED = 6;

const REC_MODES = [['Continuous', 'Continuous'], ['Compressed', 'Compressed time'],
    ['Per over', 'One file for each transmission']];

/* "125" -> "2:05" for the screen */
function clock(seconds) {
    const two = (n) => String(n).padStart(2, '0');
    const h = Math.floor(seconds / 3600), m = Math.floor(seconds / 60) % 60;
    return (h ? h + ':' + two(m) : m) + ':' + two(seconds % 60);
}

/* ... and "2 minutes 5 seconds" for speech */
function spokenTime(seconds) {
    const parts = [[Math.floor(seconds / 3600), 'hour'], [Math.floor(seconds / 60) % 60, 'minute'],
        [seconds % 60, 'second']].filter((p) => p[0])
        .map((p) => p[0] + ' ' + p[1] + (p[0] === 1 ? '' : 's'));
    return parts.join(' ') || '0 seconds';
}

function minutes(v) {
    return [v + ' min', v + (v === 1 ? ' minute' : ' minutes')];
}

/* In the order the DSP reads them:
 * key: [default, choices, format -> [screen, speech], label on screen, label spoken] */
const RECORDING = {
    mode: [0, [0, 1, 2], (v) => REC_MODES[v], 'Mode', 'Recording mode'],
    pause: [500, [0, 250, 500, 1000, 1500, 2000],
        (v) => [v / 1000 + ' s', v / 1000 + (v === 1000 ? ' second' : ' seconds')],
        'Pause', 'Longest pause in compressed time'],
    mine: [1, [0, 1], (v) => FORMAT.onoff(v), 'My audio', 'Record my transmissions'],
    buffer: [5, [0, 1, 2, 5, 10, 15], (v) => v ? minutes(v) : ['Off', 'Off'], 'Keep last',
        'Recent audio kept for saving'],
    file: [15, [5, 15, 30, 60], minutes, 'File length', 'Longest file'],
    full: [0, [0, 1], (v) => v ? ['44.1 kHz', '44.1 kilohertz'] : ['Codec', 'Match codec'],
        'Sample rate', 'Recording sample rate'],
    log: [0, [0, 1], (v) => FORMAT.onoff(v), 'Time log', 'Time log text file']
};

let recRevision = 1;
let lastRecAt = 0;
let seenRec = null; /* the last event announced */

function loadRecording(stored) {
    const saved = stored.rec && typeof stored.rec === 'object' ? stored.rec : {};
    const rec = {};
    Object.keys(RECORDING).forEach((key) => {
        const spec = RECORDING[key];
        rec[key] = spec[1].indexOf(saved[key]) >= 0 ? saved[key] : spec[0];
    });
    return rec;
}

function recString() {
    return recRevision + '|' + Object.keys(RECORDING).map((key) => settings.rec[key]).join(',');
}

function sendRecording() {
    lastRecAt = Date.now();
    send('rec_config', recString());
}

/* Called with every status poll: until the DSP has the latest settings. */
function syncRecording() {
    if (num('rcv') !== recRevision && Date.now() - lastRecAt >= PROC_SEND_MS) sendRecording();
}

function recParam(key) {
    const spec = RECORDING[key];
    return param({
        label: spec[3],
        spoken: spec[4],
        choices: spec[1],
        get: () => settings.rec[key],
        set: (v) => {
            settings.rec[key] = v;
            recRevision++;
            saveSoon();
            needsRedraw = true;
            if (Date.now() - lastRecAt >= PROC_SEND_MS) sendRecording();
        },
        format: spec[2]
    });
}

/* Record button: start or stop. The DSP's report is what gets announced. */
function toggleRecord() {
    const on = num('rec') ? 0 : 1;
    send('record', on);
    status.rec = String(on); /* until the next poll, for a quick second press */
    needsRedraw = true;
}

/* Capture button: save what has just been heard. */
function saveRecent() {
    if (!settings.rec.buffer) sayNav('Keeping recent audio is turned off, in Recording');
    else if (!num('ch')) sayNav('Nothing to save yet');
    else send('capture', 1);
}

/* Loop button: the last transmission again. With Shift it is also sent to the
 * node, as a transmission of ours. */
function replayLast(onTheAir) {
    if (num('lp')) {
        send('replay', 0);
        status.lp = '0';
        say('Replay stopped'); /* waits out the transmission, if it was on the air */
    } else if (onAir()) {
        return;
    } else if (!num('lo')) {
        sayNav('Nothing to replay yet');
    } else if (onTheAir && !num('ready')) {
        sayNav(num('link') === LINK_IDLE ? 'Not connected' : 'Not connected yet');
    } else {
        send('replay', onTheAir ? 2 : 1);
        status.lp = '1';
        /* the DSP waits a second before playing or keying */
        speakNow(onTheAir ? 'Replay on air' : 'Replay');
    }
    needsRedraw = true;
}

function recordingNews() {
    const seconds = num('rd'), files = num('rn');
    switch (num('rr')) {
    case REC_STARTED: return 'Recording';
    case REC_STOPPED:
        if (!files) return 'Recording stopped, nothing recorded';
        return 'Recording stopped, ' + spokenTime(seconds) +
            (files > 1 ? ', ' + files + ' files' : '');
    case REC_SAVED: return 'Saved the last ' + spokenTime(seconds);
    case REC_EMPTY: return 'Nothing to save yet';
    case REC_FULL: return 'Storage is nearly full. Nothing more can be recorded';
    case REC_FAILED: return 'Recording failed. The file could not be written';
    default: return '';
    }
}

function pollRecording() {
    const event = num('rv');
    if (seenRec !== null && event !== seenRec) {
        const news = recordingNews();
        if (news) say(news);
    }
    seenRec = event;
}

const RECORD_ITEMS = [
    {
        label: () => 'Record',
        value: () => num('rec') ? clock(num('rs')) : 'Off',
        spoken: () => num('rec') ? 'recording, ' + spokenTime(num('rs')) : 'off',
        click: () => toggleRecord(),
        silent: true
    },
    {
        label: () => 'Save recent',
        value: () => num('ch') ? clock(num('ch')) : settings.rec.buffer ? 'Empty' : 'Off',
        spoken: () => num('ch') ? spokenTime(num('ch')) + ' held'
            : settings.rec.buffer ? 'nothing yet' : 'off',
        click: () => saveRecent(),
        silent: true
    },
    {
        label: () => 'Replay',
        spokenLabel: 'Replay last transmission',
        value: () => num('lp') ? 'Playing' : num('lo') ? clock(num('lo')) : 'None',
        spoken: () => num('lp') ? 'playing' : num('lo') ? spokenTime(num('lo')) : 'none yet',
        click: () => replayLast(),
        silent: true
    }
].concat(Object.keys(RECORDING).map((key) => valueItem(recParam(key))));
const RECORD_VIEW = audioView('Recording', 'Recording.', RECORD_ITEMS);
