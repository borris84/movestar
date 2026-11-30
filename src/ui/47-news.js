/* ---- dropped connections, and news from the link -------------------------- */

/* A connection that is lost, not one that either end hung up, can be made
 * again. Every attempt is a fresh login, so there are only a few of them, with
 * growing gaps. */
const RETRY_SECONDS = [3, 10, 30, 60, 120];
/* Failures that may pass by themselves. Anything else, such as a refused login
 * or a node that turns us away, ends the attempts. */
const RETRY_AFTER = ['Connection lost', 'No response from node', 'Network error', 'Timed out',
    'Server error', 'Unexpected reply', 'Node not found in DNS', 'No address for node',
    'Resolver unavailable', 'Could not place the call'];
let retry = null; /* {node, made, at: time of the next attempt, 0 while one runs} */
let lastNode = ''; /* the node of the connection that is up, or was last */

/* Joins and departures are gathered for a moment and spoken together, and not
 * too often: a busy hub changes all the time. */
const NEWS_SETTLE_MS = 5000, NEWS_GATHER_MS = 3000, NEWS_SPACING_MS = 10000;
const NEWS_NAMED = 2; /* more than this are counted instead of named */
let news = null; /* {known, joined, left, since, spokenAt, readyAt} */
let message = null; /* the last text message: {from, text} */
let messageSeen = 0;

function resetNews() {
    retry = null;
    lastNode = '';
    news = { known: null, joined: [], left: [], since: 0, spokenAt: 0, readyAt: 0 };
    message = null;
    messageSeen = 0;
}

/* The setting changed: what was gathered is dropped. */
function resetAnnouncements() {
    news.joined = [];
    news.left = [];
}

function retryPending() {
    return !!retry;
}

function retrySeconds() {
    return retry && retry.at ? Math.max(0, Math.ceil((retry.at - Date.now()) / 1000)) : 0;
}

function cancelRetry() {
    retry = null;
}

function planRetry() {
    retry.at = Date.now() + RETRY_SECONDS[retry.made] * 1000;
}

/* The connection is up. */
function callStarted(node) {
    retry = null;
    lastNode = node;
    news.readyAt = Date.now();
}

/* The DSP went idle: why. */
function callEnded(why) {
    const wasUp = !!seen.ready;
    message = null;
    if (retry && !retry.at) { /* one of our attempts failed */
        if (RETRY_AFTER.indexOf(why) >= 0 && retry.made < RETRY_SECONDS.length) {
            planRetry();
            return;
        }
        say('Could not reconnect to ' + speakNode(retry.node) + '. ' + why);
        retry = null;
    } else if (settings.reconnect && wasUp && num('failed') && why === 'Connection lost' &&
        status.node === lastNode) {
        retry = { node: lastNode, made: 0, at: 0 };
        planRetry();
        say(why + '. Reconnecting in ' + RETRY_SECONDS[0] + ' seconds');
    } else {
        say(why);
    }
}

/* Called every tick. */
function retryIfDue() {
    if (!retry || !retry.at || Date.now() < retry.at) return;
    if (num('link') !== LINK_IDLE) {
        retry = null;
        return;
    }
    retry.at = 0;
    retry.made++;
    releaseAll();
    send('connect', retry.node);
}

/* A name from the node's list: a node number, or a person's call sign. */
function speakLinked(name) {
    return /^\d+$/.test(name) ? speakNode(name) : speakCalls(name);
}

/* The node's list changed: note who joined and who left. */
function noteLinks(list) {
    if (num('link') !== LINK_UP || list.cut) { /* a shortened list proves nothing */
        news.known = null;
        return;
    }
    const now = list.list.filter((l) => l.mode !== 'C').map((l) => l.name);
    const before = news.known;
    news.known = now;
    if (!settings.announce || !before || !num('ready') ||
        Date.now() - news.readyAt < NEWS_SETTLE_MS) return;
    /* someone who leaves and is back before it was said is not news */
    const note = (name, to, undoes) => {
        const at = undoes.indexOf(name);
        if (at >= 0) {
            undoes.splice(at, 1);
            return;
        }
        if (!news.joined.length && !news.left.length) news.since = Date.now();
        to.push(name);
    };
    now.filter((n) => before.indexOf(n) < 0)
        .forEach((n) => note(n, news.joined, news.left));
    before.filter((n) => now.indexOf(n) < 0)
        .forEach((n) => note(n, news.left, news.joined));
}

function changeText(names, what) {
    if (!names.length) return '';
    return names.length > NEWS_NAMED ? names.length + ' nodes ' + what
        : names.map(speakLinked).join(' and ') + ' ' + what;
}

/* Called every tick. Waits for a quiet moment: it is the least urgent speech. */
function sayNews() {
    if (!settings.announce || num('link') !== LINK_UP) {
        news.joined = [];
        news.left = [];
        return;
    }
    const now = Date.now();
    if (!news.joined.length && !news.left.length) return;
    if (now - news.since < NEWS_GATHER_MS || now - news.spokenAt < NEWS_SPACING_MS ||
        now < speechUntil || onAir()) return;
    const text = [changeText(news.joined, 'connected'), changeText(news.left, 'disconnected')]
        .filter((x) => x).join('. ');
    news.joined = [];
    news.left = [];
    news.spokenAt = now;
    speakNow(text);
}

function messageSpoken() {
    return 'Message from ' + speakLinked(message.from) + ': ' + speakCalls(message.text);
}

/* Called with every status poll. */
function pollMessage() {
    if (num('ms') === messageSeen) return;
    const raw = host_module_get_param('message');
    if (raw === null || raw === undefined) return; /* it was changing: next time */
    messageSeen = num('ms');
    const m = /^\d+\|([^|]+)\|(.*)$/.exec(String(raw));
    message = m ? { from: m[1], text: m[2] } : null;
    needsRedraw = true;
    if (message && settings.announce) say(messageSpoken());
}
