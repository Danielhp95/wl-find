.pragma library
.import "vim-regex.js" as VimRegex
// What the find bar (wl-find.qml) searches the screen with: from the lines of
// words wl-find-ocr reads, the boxes of what was asked for.

// The types of text that --type and Ctrl+T find, as kitty's `kitten hints
// --type` does, a pattern for each.
//
// url: a scheme and "://", then characters up to a space or a quote; it ends on
// one that is not punctuation, or on a ")" that closes a "(" inside it, as in
// en.wikipedia.org/wiki/Foo_(bar). Browsers hide the scheme in their address
// bar (Firefox shows github.com/a/b), so a host with no scheme is one too, when
// it has a "/" after it, starts with www., or ends in a common top-level domain
// (example.com), and not after an "@", a "/" or a ".", as in me@example.com:
// README.md and foo.tar.gz are not URLs. So is localhost, or a host by its
// number, with a port or a path.
//
// path: from the start of a word, or after the "host:" of another computer or
// of a prompt, either something with a "/" in it (src/main.rs, ~/.zshrc, ocr/),
// or a name with an extension (Cargo.lock). It does not end on punctuation, nor
// on a "/". 24/7, N/A and "e.g." are none, nor is what has a dot in it as code
// does: self.foo, nn.Module, f.read(x).
const TYPES = (() => {
    // In neither: what is around a word, or is drawn there.
    const not = "[:space:]<>\"'`|«»‹›←-⇿─-▟";
    const u = String.raw`[^${not}()\\]`, closed = String.raw`\(${u}*\)`;
    const rest = String.raw`%(${u}|${closed})*%([^${not}()\\.,:;!?*\]}]|${closed})`;
    const host = String.raw`%([[:alnum:]][-[:alnum:]]*\.)+`, code = String.raw`%(%(self|this|cls)\.)@!`;
    const p = String.raw`[^${not}(){},;*=[\]]`;
    return {
        url: String.raw`\v\c%(<%(https?|wss?|ftps?|sftp|ssh|git|file|gemini|gopher|ircs?|kitty)://${rest}`
            + String.raw`|[-[:alnum:]_@/.:~]@<!${code}%(www\.${host}\a{2,}>|${host}\a{2,}>%(:\d+)?/@=`
            + String.raw`|${host}%(com|org|net|io|dev|edu|gov|ai|co|wiki|uk|eu|de|es|fr)>%([-([=_]|\.\w)@!`
            + String.raw`|%(localhost|%(\d+\.){3}\d+)>%(:\d|/\D)@=)%(${rest})?)`,
        path: String.raw`\v\C%([^${not}({,;*=[]@<!|:@<=[~/]@=)%([-.@_[:alnum:]]+:[~/]|\w/\w?${p}@!|\a\.\a>)@!${code}%(${p}*\a)@=`
            + String.raw`%(%(${p}*/)@=${p}*[^${not}(){},;*=[\]./:!?$]|${p}*\.%(\l\w*|[[:upper:]]+)%(\.\d+)*>%([([]|\.\w)@!)`
    };
})();

// Text as it is compared: compatibility forms folded (the "ﬁ" the recogniser
// reads off a ligature is "fi"), and curly quotes, primes and long dashes made
// the plain ones a keyboard types.
function fold(text) {
    return text.normalize("NFKC")
        .replace(/[\u2018\u2019\u201a\u201b\u2032]/g, "'")
        .replace(/[\u201c\u201d\u201e\u201f\u2033]/g, '"')
        .replace(/[\u2010-\u2015\u2212]/g, "-");
}

// A line of an output, as it is searched: its words joined by a space, so that
// a match may span them, as they were read (`shown`) and as they compare
// (`text`), letter for letter: what folds to more is that in both.
function lineOf(output, words) {
    words = words.map(w => ({
        text: w.text.replace(/[^ -~]/gu, c => fold(c).length === c.length ? c : fold(c)), x: w.x, y: w.y, w: w.w, h: w.h
    }));
    const shown = words.map(w => w.text).join(" ");
    return { output: output, words: words, shown: shown, text: shown.replace(/[^ -~]/gu, fold), typed: {} };
}

// Every match of a pattern in a text, but for those of nothing.
function matches(pattern, text) {
    const found = [];
    for (let at = 0, match; (match = pattern.search(text, at)) !== null; at = Math.max(match.end, at + 1))
        if (match.end > match.start) found.push(match);
    return found;
}

// All there is of a type in a line, which keeps it: the patterns, `compiled` as
// they are needed, are long, and each letter typed only says which of them it
// is to be. (They are slow to search with, too, and find nothing in a word that
// has none of these signs.) No URL is a path.
function typed(line, type, compiled) {
    if (line.typed[type] === undefined) {
        compiled[type] = compiled[type] || VimRegex.compile(TYPES[type]);
        const found = [], word = /\S*[.\/:]\S*/g;
        for (let run; (run = word.exec(line.text)) !== null; )
            for (const m of matches(compiled[type], run[0])) found.push({ start: run.index + m.start, end: run.index + m.end });
        line.typed[type] = type === "url" ? found
            : found.filter(p => !typed(line, "url", compiled).some(u => u.start < p.end && u.end > p.start));
    }
    return line.typed[type];
}

// Where `query`, a pattern as it was typed, matches: { boxes, bad }, a box per
// match, or bad if it is no pattern. With a `type`, all of that type, or those
// of them that the query matches. Case goes as in Neovim with 'ignorecase' and
// 'smartcase'. The boxes go in the order Tab takes them: output by output, as
// in `outputs`, and on each as it is read, a row at a time.
function find(query, type, lines, outputs) {
    const boxes = [], compiled = {};
    try {
        const pattern = query.trim() === "" ? null : VimRegex.compile(fold(query));
        lines.forEach((line, i) => {
            const found = type !== "" ? typed(line, type, compiled).filter(m => !pattern || pattern.search(line.text.slice(m.start, m.end), 0))
                : pattern ? matches(pattern, line.text) : [];
            for (const m of found) boxes.push(box(lines, i, m, type));
        });
    } catch (e) {
        return { boxes: [], bad: true };
    }
    const rank = b => outputs.indexOf(b.output);
    // On one row when their middles are less than half a line apart.
    boxes.sort((a, b) => rank(a) - rank(b)
        || (Math.abs(a.y + a.h / 2 - b.y - b.h / 2) < Math.min(a.h, b.h) / 2 ? a.x - b.x : a.y - b.y));
    return { boxes: boxes, bad: false };
}

// The box of a match in the line at `at`, with the text matched, and the type
// it is of, if any. It covers only the matched letters, sized by their share of
// the word. (Qt copies all that is in one for each it draws: not the line.)
function box(lines, at, match, kind) {
    const line = lines[at];
    let x = Infinity, y = Infinity, right = -Infinity, bottom = -Infinity;
    let wordStart = 0;
    for (const w of line.words) {
        const from = Math.max(match.start - wordStart, 0);
        const to = Math.min(match.end - wordStart, w.text.length);
        if (to > from) {
            x = Math.min(x, w.x + w.w * from / w.text.length);
            right = Math.max(right, w.x + w.w * to / w.text.length);
            y = Math.min(y, w.y);
            bottom = Math.max(bottom, w.y + w.h);
        }
        wordStart += w.text.length + 1;
    }
    return {
        output: line.output, x: x, y: y, w: right - x, h: bottom - y,
        text: line.shown.slice(match.start, match.end), kind: kind, at: at, start: match.start, end: match.end
    };
}

// What `action` is to be done to, of the matches: a part of a URL or of a path
// is opened whole, and where all of them say the same, one will do.
function chosen(boxes, action, lines) {
    if (action !== "copy" && action !== "open") return boxes;
    const compiled = {};
    if (action === "open") boxes = boxes.map(b => {
        for (const type in TYPES)
            for (const m of typed(lines[b.at], type, compiled))
                if (m.start <= b.start && m.end >= b.end) return box(lines, b.at, m, type);
        return b;
    });
    return boxes.every(b => b.text === boxes[0].text) ? boxes.slice(0, 1) : boxes;
}
