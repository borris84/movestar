/* ---- screen and LEDs ------------------------------------------------------ */

function park() {
    if (typeof host_suspend_overtake !== 'function') {
        sayNav('Background is not available on this version of Schwung');
        return;
    }
    releaseAll();
    entryClose();
    if (settings.parkTold) {
        speakNow('Movestar in background');
    } else { /* said once: it is easy to lose the connection by surprise */
        speakNow('Movestar in background. Opening another tool disconnects it');
        settings.parkTold = 1;
        saveSettings();
    }
    host_suspend_overtake();
}

function updateLeds(force) {
    const tx = num('tx') !== TX_IDLE;
    const ready = !!num('ready');
    const busy = num('link') !== LINK_IDLE;
    if (!entry) { /* otherwise the pads belong to the keyboard */
        const keypad = !!frame().view.keypad;
        const ptt = tx ? Red : num('rx') ? Green : ready ? DarkGrey : Black;
        for (let note = 68; note <= 99; note++) {
            const color = keypad ? (DTMF_PADS[note] ? White : Black)
                : PTT_PADS.indexOf(note) >= 0 ? ptt : Black;
            setLED(note, color, force);
        }
    }
    for (let slot = 1; slot <= STEP_COUNT; slot++) {
        const node = entry ? '' : speedDials[slot];
        let color = node ? LightGrey : Black;
        if (node && busy && status.node === node) {
            /* flashes while connecting */
            color = ready || Math.floor(Date.now() / 300) % 2 ? Green : Black;
        }
        setLED(MoveStep1 + slot - 1, color, force);
    }
    setButtonLED(MovePlay, tx ? WhiteLedBright : ready && !entry ? WhiteLedDim : WhiteLedOff,
        force);
    setButtonLED(MoveDelete, busy || entry || retryPending() ? WhiteLedDim : WhiteLedOff,
        force);
    [MoveRow1, MoveRow2, MoveRow3, MoveRow4].forEach((button) =>
        setButtonLED(button, entry ? Black : AzureBlue, force));
    setButtonLED(MoveSample, entry ? Black : LightGrey, force);
    setButtonLED(MoveRec, num('rec') ? Red : entry ? Black : DarkGrey, force);
    setButtonLED(MoveCapture, !entry && num('ch') ? WhiteLedDim : WhiteLedOff, force);
    setButtonLED(MoveLoop, num('lp') ? WhiteLedBright
        : !entry && num('lo') ? WhiteLedDim : WhiteLedOff, force);
    setButtonLED(MoveMute, entry ? WhiteLedOff : muted ? WhiteLedBright : WhiteLedDim, force);
    setButtonLED(MoveUndo, !entry && !busy && recents.length ? WhiteLedDim : WhiteLedOff,
        force);
    setButtonLED(MoveUp, entry ? WhiteLedOff : WhiteLedDim, force);
    setButtonLED(MoveDown, entry ? WhiteLedOff : WhiteLedDim, force);
    setButtonLED(MoveCopy, entry ? WhiteLedOff : WhiteLedDim, force);
    setButtonLED(MoveLeft, entry ? WhiteLedDim : WhiteLedOff, force);
    setButtonLED(MoveRight, entry ? WhiteLedDim : WhiteLedOff, force);
}

function draw() {
    if (entry) {
        entryDraw();
        return;
    }
    const view = frame().view;
    selectedItem(); /* keeps the selection inside a list that shrank */
    clear_screen();
    const state = num('tx') !== TX_IDLE ? 'TX' : num('lp') ? 'PLAY' : muted ? 'MUTE'
        : num('rx') ? 'RX'
            : num('ready') && stack.length === 1 && !num('rec') ? codecName(status.codec) : '';
    drawMenuHeader(view.title(), num('rec') ? ('REC ' + state).trim() : state);
    drawMenuList({
        items: items(),
        selectedIndex: frame().selected,
        getLabel: (item) => item.label(),
        getValue: (item) => frame().editing && item === selectedItem()
            ? '[' + item.value() + ']' : item.value(),
        valueAlignRight: true,
        prioritizeSelectedValue: true,
        announce: false
    });
    drawMenuFooter(view.footer || ['Click: select', 'Back: back']);
    host_flush_display();
    needsRedraw = false;
}

let speakerWas = true;

/* The DSP mutes the sidetone by itself; the user is told. */
function watchHeadphones() {
    const speaker = speakerInUse();
    if (speaker && !speakerWas && settings.audio.side) {
        say('Sidetone muted: headphones disconnected');
    }
    speakerWas = speaker;
}

/* ---- host callbacks ------------------------------------------------------- */

globalThis.init = function () {
    stack = [{ view: HOME_VIEW, selected: 0 }];
    entry = null;
    shiftHeld = false;
    status = {};
    seen = null;
    waiting = [];
    latched = { play: false, pad: false };
    held = { play: false, pads: {} };
    keyId = 0;
    nextKeyId = (Date.now() % 0x3ffffff0) + 1;
    lastHostState = '';
    session = '';
    pending = {};
    nodeStats = {};
    autoChecked = false;
    later = null;
    speechUntil = 0;
    resetLinkState();
    resetNews();
    saveDueAt = 0;
    lastProcAt = 0;
    lastRecAt = 0;
    seenRec = null;
    speakerWas = true;
    requestId = Date.now() % 1000000000; /* never what a new DSP reports */
    configText = '';
    useConfig({});
    refreshBook();
    loadSettings();
    loadRecents();
    loadDirectory();
    procRevision = (Date.now() % 1000000000) + 1;
    recRevision = (Date.now() % 1000000000) + 1;
    configRevision = (Date.now() % 1000000000) + 1;
    needsRedraw = true;
    refreshHostState();
    updateLeds(true);
    let hello = 'Movestar. ' + (settings.node ? speakNode(settings.node)
        : 'No node set. Choose Quick connect');
    if (!config.callsign || !passwordSaved()) {
        hello += '. Set your call sign and password in Account';
    }
    speakNow(hello);
};

globalThis.onResume = function () {
    refreshBook();
    lastHostState = '';
    needsRedraw = true;
    shiftHeld = false;
    updateLeds(true);
    if (entry) entryLeds();
    sayNav('Movestar resumed. ' + describe(HOME_ITEMS[0]));
};

globalThis.tick = function () {
    /* The controls are out of reach in the background: never stay keyed. */
    if (globalThis.overtakeParked && wantsKey()) {
        releaseAll();
        return;
    }

    /* At most one param write per tick. */
    refreshHostState();

    const now = Date.now();
    if (now - lastPollAt >= STATUS_POLL_MS) {
        lastPollAt = now;
        pollStatus();
    }
    if (now - lastBookAt >= BOOK_REFRESH_MS) {
        lastBookAt = now;
        refreshBook();
    }
    if (waiting.length && !onAir()) speakNow(waiting.splice(0).join('. '));
    sayLater();
    retryIfDue();
    sayNews();
    saveIfDue();
    watchHeadphones();
    if (!globalThis.overtakeParked) {
        updateLeds(false);
        if (needsRedraw) draw();
    }
};

/* A button that opens a view from anywhere. */
function fromHome(open) {
    goHomeQuiet();
    open();
}

function turnWheel(step) {
    const item = selectedItem();
    if (frame().editing && item.param) {
        stepParam(item.param, step);
        sayNav(paramText(item.param, true));
    } else if (frame().editing && item.step) {
        item.step(step);
        sayNav(item.spoken());
    } else if (shiftHeld && item.move) {
        item.move(step);
    } else {
        const f = frame();
        const next = Math.max(0, Math.min(items().length - 1, f.selected + step));
        if (next === f.selected) return;
        f.selected = next;
        sayNav(describe(selectedItem()));
    }
    needsRedraw = true;
}

globalThis.onMidiMessageInternal = function (data) {
    if (!data) return;
    const type = data[0] & 0xF0;
    if (type === 0xB0 && data[1] === MoveShift) shiftHeld = data[2] > 0;
    /* recording works from every screen, the keyboard included */
    if (type === 0xB0 && data[1] === MoveRec) {
        if (data[2] > 0) toggleRecord();
        return;
    }
    if (type === 0xB0 && data[1] === MoveCapture) {
        /* Shift+Capture belongs to Schwung */
        if (data[2] > 0 && !shiftHeld) saveRecent();
        return;
    }
    if (type === 0xB0 && data[1] === MoveLoop) {
        if (data[2] > 0) replayLast(shiftHeld);
        return;
    }
    if (entry) {
        entryMidi(data);
        return;
    }

    if (type === 0x90 || type === 0x80) {
        const note = data[1];
        const down = type === 0x90 && data[2] > 0;
        if (note < 8) { /* a finger resting on a knob */
            if (type === 0x90 && data[2] >= 64) knobTouched(note);
        } else if (note >= MoveStep1 && note < MoveStep1 + STEP_COUNT) {
            if (down) stepPress(note - MoveStep1 + 1, shiftHeld);
        } else if (frame().view.keypad) {
            if (down && DTMF_PADS[note]) sendDigit(DTMF_PADS[note]);
        } else if (PTT_PADS.indexOf(note) >= 0) {
            if (down) pttPress('pad', note);
            else pttRelease('pad', note);
        }
        return;
    }
    if (type !== 0xB0) return;
    const cc = data[1];
    const value = data[2];

    if (cc >= MoveKnob1 && cc < MoveKnob1 + 8) {
        const delta = decodeDelta(value);
        if (delta) knobTurned(cc - MoveKnob1, delta);
    } else if (cc === MovePlay) {
        if (value > 0) pttPress('play');
        else pttRelease('play');
    } else if (cc === MoveMainKnob) {
        const delta = decodeDelta(value);
        if (delta) turnWheel(delta > 0 ? 1 : -1);
    } else if (!(value > 0)) {
        return;
    } else if (cc === MoveDelete) {
        disconnect();
    } else if (cc === MoveRow1) {
        fromHome(() => openView(QUICK_VIEW));
    } else if (cc === MoveRow2) {
        fromHome(() => openView(NODES_VIEW));
    } else if (cc === MoveRow3) {
        fromHome(() => openView(STATS_VIEW));
    } else if (cc === MoveRow4) {
        fromHome(openDtmf);
    } else if (cc === MoveSample) {
        fromHome(openWhere);
    } else if (cc === MoveUp) {
        nudgeVolume(1);
    } else if (cc === MoveDown) {
        nudgeVolume(-1);
    } else if (cc === MoveUndo) {
        reconnect();
    } else if (cc === MoveMute) {
        setMute(!muted);
    } else if (cc === MoveCopy) {
        const node = contextNode();
        if (node) addFavorite(node);
        else sayNav('No node to add');
    } else if (cc === MoveMainButton && frame().editing) {
        frame().editing = false;
        sayNav(describe(selectedItem()));
        needsRedraw = true;
    } else if (cc === MoveMainButton) {
        const item = selectedItem();
        item.click();
        if (!item.silent) sayNav(describe(selectedItem()));
        needsRedraw = true;
    } else if (cc === MoveBack) {
        /* Shift+Back is taken by the host: full exit. */
        if (frame().editing) {
            frame().editing = false;
            sayNav(describe(selectedItem()));
            needsRedraw = true;
        } else if (stack.length > 1) goBack();
        else park();
    }
};

globalThis.onMidiMessageExternal = function () {};
