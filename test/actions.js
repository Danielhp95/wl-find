// Holds wl-find.nu to what it does with a match once it is chosen: what is
// copied and what is opened, with an xdg-open and a wl-copy of its own.
//
//   node test/actions.js   (with nu on PATH)
const { spawn, spawnSync } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");

const top = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), "wl-find-actions-")));
// (A name that no other file has: a path is looked for wherever a program runs.)
const own = `zq${process.pid}`;
for (const file of ["Voxel0verlay.tsx", "l1_loss.py", "__init__.py", "both/l1", "both/ll", "[x].md"].map(f => `project/${own}/${f}`).concat(`home/${own}.md`, `other/${own}/l1_loss.py`)) {
    fs.mkdirSync(path.dirname(path.join(top, file)), { recursive: true });
    fs.writeFileSync(path.join(top, file), "");
}
fs.mkdirSync(path.join(top, "bin"));
for (const [name, does] of [["xdg-open", `printf %s "$1" > ${top}/part; mv ${top}/part ${top}/out`], ["wl-copy", `cat > ${top}/out`]])
    fs.writeFileSync(path.join(top, "bin", name), `#!/bin/sh\n${does}\n`, { mode: 0o755 });

let failed = 0, checks = 0;
// What `command` of wl-find.nu leaves of a match that says `text`.
function leaves(command, text, kind, want) {
    checks++;
    const out = path.join(top, "out");
    const run = spawnSync("nu", ["-n", "-c", `source ${path.join(__dirname, "..", "wl-find.nu")}; ${command} ($env.MATCH | from json)`],
        { env: { ...process.env, HOME: path.join(top, "home"), PATH: `${path.join(top, "bin")}:${process.env.PATH}`, MATCH: JSON.stringify({ text, kind }) }, encoding: "utf8" });
    if (run.error) throw run.error;
    for (let tries = 0; !fs.existsSync(out) && tries < 200; tries++) spawnSync("sleep", ["0.01"]);
    const got = fs.existsSync(out) ? fs.readFileSync(out, "utf8") : run.stderr;
    fs.rmSync(out, { force: true });
    if (got === want) return;
    failed++;
    console.log(`${command} ${text}: want ${want}, got ${got}`);
}
const copies = (text, want, kind = "path") => leaves("copy-match", text, kind, want);
const opens = (text, want, kind = "path") => leaves("open-match", text, kind, want);

// A program in a terminal in one directory, and then, in another, one in the
// terminal that was typed in last.
const terminal = cwd => spawn("script", ["-qec", "sleep 60", "/dev/null"], { cwd: path.join(top, cwd), stdio: "ignore", detached: true });
const running = [terminal("other")];
spawnSync("sleep", ["1.1"]);
running.push(terminal("project"));
spawnSync("sleep", ["0.3"]);
const file = name => path.join(top, "project", own, name);
try {
    // As the disk has it, with the place in it that was read.
    copies(`${own}/voxelOver1ay.tsx:12:5`, `${own}/Voxel0verlay.tsx:12:5`);
    copies(`./${own}/11_l0ss.py`, `./${own}/l1_loss.py`);
    copies(`${own}/_init_.py`, `${own}/__init__.py`);
    copies(`../project/${own}/L1_loss.py`, `../project/${own}/l1_loss.py`);
    copies(`~/${own}.MD`, `~/${own}.md`);
    copies(`${top}/project/${own}/[X].md`, file("[x].md"));
    // But as it was read, if there is none, or two that look like it.
    copies(`${own}/nothing.rs:3`, `${own}/nothing.rs:3`);
    copies(`${own}/both/lI`, `${own}/both/lI`);
    copies(`${own}/both/l1`, `${own}/both/l1`);
    copies(`${own}/L1_loss.py`, `${own}/L1_loss.py`, "");
    copies("it’s “a” $HOME `b` ~", "it’s “a” $HOME `b` ~", "");

    opens(`${own}/l1_loss.py:12`, file("l1_loss.py"));
    opens(`~/${own}.md`, path.join(top, "home", `${own}.md`));
    opens("https://github.com/a/b?c=d&e", "https://github.com/a/b?c=d&e", "url");
    opens("github.com/a/b", "https://github.com/a/b", "url");
    opens("localhost:5173/x", "http://localhost:5173/x", "url");
    opens("192.168.1.20:3000", "http://192.168.1.20:3000", "url");
    opens("mailto:me@example.com", "mailto:me@example.com", "");
} finally {
    for (const child of running) process.kill(-child.pid);
    fs.rmSync(top, { recursive: true });
}
console.log(`${checks - failed}/${checks} as wanted`);
if (failed) process.exit(1);
