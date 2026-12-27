// Holds the --type presets of find.js to what a line of the screen should give,
// and to Neovim: every match of each pattern in each line has to be the one
// listed here, in vim-regex.js and in nvim's matchstrlist() alike.
//
//   node test/presets.js   (with nvim on PATH)
const { spawnSync } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");

// (QML's own .pragma and .import are none of node's.)
const source = name => fs.readFileSync(path.join(__dirname, "..", name), "utf8").replace(/^\.(pragma|import) .*$/gm, "");
const { compile } = new Function(source("vim-regex.js") + "; return { compile };")();
const presets = new Function(source("find.js") + "; return TYPES;")();

// Each line, and the matches it should give, left to right.
const expected = {
    url: [
        ["", []],
        ["nothing to open here", []],
        ["see https://example.com/a/b?x=1&y=2.", ["https://example.com/a/b?x=1&y=2"]],
        ["http://localhost:8080/path", ["http://localhost:8080/path"]],
        // Quotes and brackets around it are not part of it.
        ["\"http://localhost:8080/path\", then", ["http://localhost:8080/path"]],
        ["'https://a.b/c'", ["https://a.b/c"]],
        ["<https://a.b/c>", ["https://a.b/c"]],
        ["[https://a.b/c]", ["https://a.b/c"]],
        ["(see https://a.b/c)", ["https://a.b/c"]],
        // Nor is the punctuation that ends a sentence.
        ["go to https://a.b/c, or https://d.e/f. Then", ["https://a.b/c", "https://d.e/f"]],
        ["is it https://a.b/c?", ["https://a.b/c"]],
        ["https://a.b/c;", ["https://a.b/c"]],
        ["https://a.b/c:", ["https://a.b/c"]],
        // A ")" is, when it closes a "(" inside.
        ["(https://en.wikipedia.org/wiki/Foo_(bar)) and more", ["https://en.wikipedia.org/wiki/Foo_(bar)"]],
        ["https://en.wikipedia.org/wiki/Foo_(bar).", ["https://en.wikipedia.org/wiki/Foo_(bar)"]],
        ["https://a.com/(x)/foo", ["https://a.com/(x)/foo"]],
        ["https://a.com/x)", ["https://a.com/x"]],
        // Schemes, in any case.
        ["visit HTTPS://EXAMPLE.COM now, or ftp://files.x.org/pub/file.tar.gz;",
            ["HTTPS://EXAMPLE.COM", "ftp://files.x.org/pub/file.tar.gz"]],
        ["ssh://git@host/repo and git://host/repo.git", ["ssh://git@host/repo", "git://host/repo.git"]],
        ["file:///etc/passwd", ["file:///etc/passwd"]],
        ["git+https://a.b/c", ["https://a.b/c"]],
        ["https://a.b/c#frag https://d.e/f%20g", ["https://a.b/c#frag", "https://d.e/f%20g"]],
        // What is not one.
        ["https://", []],
        ["https://.", []],
        ["xhttps://a.b", []],
        ["git@github.com:user/repo.git", []],
        ["mailto:me@example.com", []],
        ["README.md foo.tar.gz Cargo.lock v1.2/x 3.14/2", []],
        ["src/main.rs ~/.config/nvim/init.lua ../a.b/c", []],
        ["a.b", []],
        // With no scheme, as a browser's address bar shows it.
        ["C 0 github.com/SonyResearch/sai/pull/39541/Changes 130% 0 D",
            ["github.com/SonyResearch/sai/pull/39541/Changes"]],
        ["example.com/path", ["example.com/path"]],
        ["see en.wikipedia.org/wiki/Foo_(bar).", ["en.wikipedia.org/wiki/Foo_(bar)"]],
        ["docs.rs/serde/latest, or crates.io.", ["docs.rs/serde/latest", "crates.io"]],
        ["www.example.co.uk and WWW.GOOGLE.COM?", ["www.example.co.uk", "WWW.GOOGLE.COM"]],
        ["(example.com)", ["example.com"]],
        ["localhost.dev:3000/api?q=1", ["localhost.dev:3000/api?q=1"]],
        ["example.community", []],
        ["fast.ai, nixos.wiki and bbc.co.uk; github.com:443", ["fast.ai", "nixos.wiki", "bbc.co.uk", "github.com:443"]],
        // ...nor a member of something in code, nor part of a longer name.
        ["self.net(x), this.io = cls.dev", []],
        ["tf.io.read_file(p) foo.com_bar foo.dev[0]", []],
        ["index.crates.io-6f17d22bba15001f/serde-1.0.2", []],
        // A server of your own, by name or by number, with a port or a path.
        ["Local: http://localhost:5173/ or localhost:5173/settings?tab=x.", ["http://localhost:5173/", "localhost:5173/settings?tab=x"]],
        ["localhost:3000, not localhost", ["localhost:3000"]],
        ["127.0.0.1:8080/api/v1 and 192.168.1.1/admin/", ["127.0.0.1:8080/api/v1", "192.168.1.1/admin/"]],
        ["ping 10.0.0.1, route 10.0.0.0/8, v1.2.3.4", []],
        // It ends at what is drawn around it, or stands between two.
        ["https://x.org/a|https://y.org/b", ["https://x.org/a", "https://y.org/b"]],
        ["│https://x.org/a│ https://y.org/b→ «https://z.org/c»\\", ["https://x.org/a", "https://y.org/b", "https://z.org/c"]],
        ["**https://x.org/a** *https://y.org/b*", ["https://x.org/a", "https://y.org/b"]],
        // But not at a sign that may be its own.
        ["https://x.org/a_b_ https://x.org/a- https://x.org/a/", ["https://x.org/a_b_", "https://x.org/a-", "https://x.org/a/"]],
        ["https://x.org/a?b=[1,2]&c=3*4", ["https://x.org/a?b=[1,2]&c=3*4"]],
    ],
    path: [
        ["", []],
        ["nothing to open here", []],
        ["Open src/main.rs, then ~/.config/nvim/init.lua: done", ["src/main.rs", "~/.config/nvim/init.lua"]],
        ["/usr/bin/env ./run.sh ../up/file.c", ["/usr/bin/env", "./run.sh", "../up/file.c"]],
        ["/etc/ and /usr/lib/", ["/etc", "/usr/lib"]],
        // Names with an extension, with no "/".
        ["Cargo.lock package.json", ["Cargo.lock", "package.json"]],
        [".gitignore and .bashrc", [".gitignore", ".bashrc"]],
        ["foo.tar.gz", ["foo.tar.gz"]],
        ["Open README.md.", ["README.md"]],
        // Quotes, brackets and "=" around it are not part of it.
        ["'src/main.rs'", ["src/main.rs"]],
        ["(see lib/foo.py)", ["lib/foo.py"]],
        ["[docs/readme.md]", ["docs/readme.md"]],
        ["<src/main.rs>", ["src/main.rs"]],
        ["--file=/tmp/x.log key=val.txt", ["/tmp/x.log", "val.txt"]],
        ["src/main.rs, src/lib.rs; src/a.rs!", ["src/main.rs", "src/lib.rs", "src/a.rs"]],
        // Compiler output keeps the position after the file's name or loses it.
        ["error in foo.rs:12:5: expected", ["foo.rs"]],
        ["src/foo.rs:12:5: error", ["src/foo.rs:12:5"]],
        ["src/foo.rs: error", ["src/foo.rs"]],
        ["PATH=/usr/bin:/usr/local/bin", ["/usr/bin:/usr/local/bin"]],
        ["$HOME/bin", ["$HOME/bin"]],
        // On another computer, or in the prompt of a shell.
        ["scp host:/etc/passwd .", ["/etc/passwd"]],
        ["(venv) me@laptop:~/Projects/wl-find$ ls", ["~/Projects/wl-find"]],
        // A directory alone, as `ls -F` and `git status` have it.
        ["node_modules/ src/ocr/", ["node_modules", "src/ocr"]],
        // It ends at what is drawn around it, or stands between two.
        ["│ src/main.rs │docs/a.md│ a/b.c→", ["src/main.rs", "docs/a.md", "a/b.c"]],
        ["src/a.rs,src/b.rs;c.rs **d/e.rs** >out.txt", ["src/a.rs", "src/b.rs", "c.rs", "d/e.rs", "out.txt"]],
        ["libfoo.so.1.27.1 changelog.Debian.gz", ["libfoo.so.1.27.1", "changelog.Debian.gz"]],
        // What is not one: a member or a call in code...
        ["self.foo.bar this.state.x nn.Module, React.Component", []],
        ["os.path.join(a, b) x.append(y) a.shape[0] f(x).bias (a+b)/x 1/x", []],
        // ...a date, a word for two, a comment, a bare "/", a number.
        ["24/7, 1/2, 3.14/2 and 12/27/2026", []],
        ["N/A, I/O, w/o or w/ e.g. this, i.e. that", []],
        ["// a comment /* block */ x", []],
        ["/ ~/ // */ /*", []],
        ["pi is 3.14 or 2.", []],
        ["end. Next", []],
    ],
};

// Every match of the pattern in the line, as the bar finds them.
function ours(pattern, subject) {
    const regex = compile(pattern);
    const found = [];
    for (let at = 0, match; (match = regex.search(subject, at)) !== null; ) {
        if (match.end > match.start) found.push(subject.slice(match.start, match.end));
        at = Math.max(match.end, at + 1);
    }
    return found;
}

const cases = [];
for (const [name, lines] of Object.entries(expected))
    for (const [subject, want] of lines)
        cases.push({ name, pattern: presets[name], subject, want });

const dir = fs.mkdtempSync(path.join(os.tmpdir(), "presets-"));
const input = path.join(dir, "in.json"), output = path.join(dir, "out.json");
fs.writeFileSync(input, JSON.stringify(cases));
const nvim = spawnSync("nvim", ["--clean", "--headless", "-l", path.join(__dirname, "nvim-matches.lua"), input, output],
    { stdio: "inherit", timeout: 120000 });
if (nvim.status !== 0) throw new Error(`nvim exited with ${nvim.status}`);
const fromNvim = JSON.parse(fs.readFileSync(output, "utf8"));
fs.rmSync(dir, { recursive: true });

let failed = 0;
cases.forEach((c, i) => {
    const here = ours(c.pattern, c.subject);
    // nvim's empty list comes back as {}.
    const there = Array.isArray(fromNvim[i]) ? fromNvim[i] : [];
    for (const [who, got] of [["here", here], ["nvim", there]]) {
        if (JSON.stringify(got) === JSON.stringify(c.want)) continue;
        failed++;
        console.log(`${c.name} on ${JSON.stringify(c.subject)}: want ${JSON.stringify(c.want)}, ${who} ${JSON.stringify(got)}`);
    }
});
console.log(`${cases.length * 2 - failed}/${cases.length * 2} as wanted (${cases.length} lines, here and in nvim)`);
if (failed) process.exit(1);
