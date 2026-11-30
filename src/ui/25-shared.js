/* ---- text formats the web page reads too ---------------------------------- */

/* The build puts this file and the node directory into web_ui.html as well, so
 * both places read favorites, node lists and the directory the same way. Keep
 * them free of anything only the device has. */

const FAVORITE_LINE = /^\s*([1-9]\d{3,6})(?:\s*\|?\s*(.*?))?\s*$/;

/* One "node | label" per line; the label is optional. */
function parseFavorites(text) {
    const out = [];
    String(text || '').split('\n').forEach((line) => {
        const m = FAVORITE_LINE.exec(line);
        if (m && !out.some((f) => f.node === m[1])) out.push({ node: m[1], label: m[2] || '' });
    });
    return out;
}

function lineNode(line) {
    const m = FAVORITE_LINE.exec(line);
    return m ? m[1] : '';
}

function favoriteLine(node, label) {
    const clean = String(label || '').replace(/[|\r\n]/g, ' ').trim();
    return clean ? node + ' | ' + clean : node;
}

/* "T2000,R2001,TW1AW" -> entries; "R000000" says the list was cut short. */
function parseLinks(text) {
    const list = [];
    const names = {};
    let cut = false;
    String(text).split(',').forEach((part) => {
        const m = /^([TRCL])([A-Za-z0-9\/-]{1,15})$/.exec(part.trim());
        if (!m) return;
        if (m[2] === '000000') cut = true;
        else if (!names[m[2]]) {
            names[m[2]] = true;
            list.push({ mode: m[1], name: m[2] });
        }
    });
    return { list: list, cut: cut };
}

