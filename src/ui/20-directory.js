/* ---- node directory ------------------------------------------------------- */

/* The public list of nodes, one "node|call sign|description|location" per
 * line. It is about 1.5 MB, so it is searched as one string, where indexOf runs
 * at native speed, rather than split into tens of thousands of objects. */
const directory = { text: null, lower: null, count: 0, names: {} };

function directorySet(raw) {
    directory.text = raw ? '\n' + String(raw).replace(/\r/g, '') + '\n' : null;
    directory.lower = null;
    directory.names = {};
    directory.count = 0;
    if (!directory.text) return;
    const rows = directory.text.match(/\n\d+\|/g);
    directory.count = rows ? rows.length : 0;
    if (!directory.count) directory.text = null;
}

function directoryLine(line) {
    const f = line.split('|');
    return {
        node: f[0],
        call: (f[1] || '').trim(),
        desc: (f[2] || '').trim(),
        where: f.slice(3).join(' ').trim()
    };
}

function directoryFind(node) {
    if (!directory.text) return null;
    if (node in directory.names) return directory.names[node];
    const at = directory.text.indexOf('\n' + node + '|');
    const found = at < 0 ? null
        : directoryLine(directory.text.slice(at + 1, directory.text.indexOf('\n', at + 1)));
    directory.names[node] = found;
    return found;
}

/* A number finds nodes starting with it. Anything else must match every word
 * somewhere in the line; an exact call sign comes first, then call signs that
 * begin with it, then the rest. Returns {total, nodes}. */
function directorySearch(query, limit) {
    const terms = String(query).toLowerCase().split(/\s+/).filter((t) => t);
    if (!directory.text || !terms.length) return { total: 0, nodes: [] };
    if (!directory.lower) directory.lower = directory.text.toLowerCase();
    const lower = directory.lower;
    const byNumber = terms.length === 1 && /^\d+$/.test(terms[0]);
    const key = byNumber ? '\n' + terms[0]
        : terms.slice().sort((a, b) => b.length - a.length)[0];
    const hits = [];
    let at = lower.indexOf(key);
    while (at >= 0) {
        const start = lower.lastIndexOf('\n', byNumber ? at : at - 1) + 1;
        const end = lower.indexOf('\n', start);
        if (end < 0) break;
        const line = lower.slice(start, end);
        const node = /^(\d+)\|/.exec(line);
        if (node && (byNumber || terms.every((t) => line.indexOf(t) >= 0))) {
            const call = (line.split('|')[1] || '').trim();
            const rank = byNumber ? 0
                : call === terms[0] ? 0 : call.indexOf(terms[0]) === 0 ? 1 : 2;
            hits.push({ rank: rank, node: node[1] });
        }
        at = lower.indexOf(key, end);
    }
    hits.sort((a, b) => a.rank - b.rank || Number(a.node) - Number(b.node));
    return {
        total: hits.length,
        nodes: hits.slice(0, limit).map((h) => directoryFind(h.node)).filter((n) => n)
    };
}
