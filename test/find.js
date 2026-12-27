// Holds find.js, what the find bar searches the screen with, to what a few
// lines of one should give.
//
//   node test/find.js
const fs = require("node:fs");
const path = require("node:path");

// (QML's own .pragma and .import are none of node's.)
const source = name => fs.readFileSync(path.join(__dirname, "..", name), "utf8").replace(/^\.(pragma|import) .*$/gm, "");
const VimRegex = new Function(source("vim-regex.js") + "; return { compile };")();
const Find = new Function("VimRegex", source("find.js") + "; return { lineOf, find, chosen };")(VimRegex);

let failed = 0, checks = 0;
function same(got, want, what) {
    checks++;
    if (JSON.stringify(got) === JSON.stringify(want)) return;
    failed++;
    console.log(`${what}: want ${JSON.stringify(want)}, got ${JSON.stringify(got)}`);
}

// A line of the screen at `x`, `y`, each letter 10 wide and 20 tall.
function line(text, y = 0, x = 0, output = "A") {
    const words = [];
    for (const word of text.split(" ")) {
        words.push({ text: word, x, y, w: 10 * word.length, h: 20 });
        x += 10 * (word.length + 1);
    }
    return Find.lineOf(output, words);
}
const find = (query, lines, type = "") => Find.find(query, type, lines, ["A", "B"]);
const texts = found => found.boxes.map(b => b.text);
const places = found => found.boxes.map(b => [b.output, b.x, b.y, b.w, b.h]);

// ---- a pattern
same(texts(find("save as", [line("Save as, or save")])), ["Save as"], "over two words, in either case");
same(texts(find("Save", [line("Save as, or save")])), ["Save"], "a capital in the pattern");
same(places(find("save as", [line("Save as, or save", 40, 5)])), [["A", 5, 40, 70, 20]], "the box of two words");
same(places(find("\\w+l", [line("a hyprland")])), [["A", 20, 0, 50, 20]], "the box of part of a word");
// (Qt copies a box, and all that is in it, for each of thousands it draws.)
same(Object.values(find("foo", [line("foo")]).boxes[0]).filter(v => typeof v === "object"), [], "nothing in a box but text and numbers");
same(find("(foo", [line("foo")]), { boxes: [], bad: true }, "no pattern");
same(find(" ", [line("foo bar")]), { boxes: [], bad: false }, "a blank");
same(find("x*", [line("foo")]), { boxes: [], bad: false }, "a match of nothing");
same(places(find("o", [line("o", 100, 0, "B"), line("o", 50, 300), line("o", 55, 10), line("o", 0, 500)])),
    [["A", 500, 0, 10, 20], ["A", 10, 55, 10, 20], ["A", 300, 50, 10, 20], ["B", 0, 100, 10, 20]], "output by output, a row at a time");
// What a keyboard does not have is found by what it has, and copied as it was
// read; but a ligature is its letters.
same(texts(find("it's \"a\" - b", [line("it’s “a” — b…")])), ["it’s “a” — b"], "quotes and dashes");
same(texts(find("file\\.\\.\\.", [line("a ﬁle…")])), ["file..."], "a ligature, and an ellipsis");
same(places(find("le", [line("ﬁle")])), [["A", 15, 0, 15, 20]], "the box of a part of a word with one");

// ---- a type, all of it or what a pattern narrows it to
const screen = [line("see https://github.com/a/b, or nixos.org/x"), line("in src/main.rs and ~/github.txt", 30)];
same(texts(find("", screen, "url")), ["https://github.com/a/b", "nixos.org/x"], "all the URLs");
same(texts(find("", screen, "path")), ["src/main.rs", "~/github.txt"], "all the paths, which no URL is");
same(places(find("hub", screen, "url")), [["A", 40, 0, 220, 20]], "the URLs with a word in them, whole");
same(texts(find("^\\~|rs$", screen, "path")), ["src/main.rs", "~/github.txt"], "the ends of a path, not of the line");
same(texts(find("see", screen, "url")), [], "a word beside one is not in it");
same(find("(git", screen, "url"), { boxes: [], bad: true }, "no pattern to narrow by");
same(texts(find("", [line("│“a/b.c”│ https://x.org/y… d/e.f→")], "path")), ["a/b.c", "d/e.f"], "what is drawn around one is no part of it");
{
    // A screen full of what costs the most to search is not a bad pattern.
    const lines = Array.from({ length: 150 }, (_, i) => line("os.path.join(a.b, self.c) and/or 12/27/2026, ".repeat(9), 14 * i));
    same(find("", lines, "path").bad, false, "a lot of text");
    same(find("(.*)*x", lines).bad, true, "but one that backtracks for ever is");
}

// ---- what is done to the matches
const chosen = (action, query, lines, type) => Find.chosen(find(query, lines, type).boxes, action, lines).map(b => [b.text, b.kind]);
same(chosen("open", "main|hub|see", screen), [["see", ""], ["https://github.com/a/b", "url"], ["src/main.rs", "path"], ["~/github.txt", "path"]], "a part of a URL or a path is opened whole");
same(chosen("copy", "main", screen), [["main", ""]], "but copied as it is");
same(chosen("copy", "", screen, "path"), [["src/main.rs", "path"], ["~/github.txt", "path"]], "copied by its type");
same(chosen("copy", "save", [line("Save"), line("Save", 40)]), [["Save", ""]], "to copy, one of two that say the same will do");
same(chosen("copy", "save", [line("Save"), line("save", 40)]).length, 2, "but not of two that do not");
same(chosen("click", "save", [line("Save"), line("Save", 40)]).length, 2, "nor to click");
same(chosen("copy", "none", screen), [], "none");

console.log(`${checks - failed}/${checks} as wanted`);
if (failed) process.exit(1);
