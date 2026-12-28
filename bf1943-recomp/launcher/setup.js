// First-run setup, run by the launcher: builds a game for this PC from the
// player's own copy. Nothing of the games ships with the launcher; this makes
// it here, per game (kGames):
//   1. the game files: Battlefield 1943's Xbox 360 package (STFS) or Bad
//      Company's disc image (.iso) is unpacked, a folder with default.xex is
//      copied, into <root>/original/<game> (one exact build each: the
//      recompiler's addresses are for it);
//   2. the build tools, through winget where missing: LLVM (clang), CMake,
//      Ninja, Python, the Visual Studio C++ build tools, the Vulkan SDK;
//   3. XenonRecomp turns default.xex into C++ (<tree>/generated/ppc);
//   4. CMake + Ninja build the exe, copied to its folder under <root>, and the
//      bots' navigation tool (tools/navgen: <src>/build/navgen and next to the exe;
//      tools/make_navs.py makes the maps' meshes with it).
// Layout (release): <root>/Launcher/BF1943Launcher.exe, <root>/src (bf1943-recomp,
// also the code both games share), <root>/src-bfbc1 (bfbc1-recomp).
const { spawn, execFileSync } = require('child_process');
const crypto = require('crypto');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { openBuildLog } = require('./buildlog');

const kGames = {
  bf1943: {
    title: 'Battlefield 1943',
    sha1: 'b5aaa325ff358d66a116000931b7204da3f14534',  // default.xex v1.06
    wrongSha1: { '1c1f22606fa1eff15bf0409214279118dc805c28':
      'This is version 1.05 of the game. Use the 1.06 package (the game updated on the console).' },
    expected: 'Battlefield 1943 version 1.06',
    unpacker: 'stfs_extract.py',
    data: 'original/v106', gameDir: 'game', exe: 'bf1943.exe', config: 'bf1943_config.toml',
  },
  bfbc1: {
    title: 'Battlefield: Bad Company',
    sha1: 'c1ad8ac5c18b1b0b23a4c3476721462852af1a93',  // default.xex of the US disc
    wrongSha1: {},
    titleId: 0x454107F9,  // every Bad Company disc: tells it from an edited or other game's file
    expected: 'the Battlefield: Bad Company USA disc',
    unpacker: 'xiso_extract.py',
    data: 'original/bfbc1', gameDir: 'game-bfbc1', exe: 'bfbc1.exe', config: 'bfbc1_config.toml',
  },
};

// The build trees: <root>/src and <root>/src-bfbc1 in a release, the repo's
// bf1943-recomp and bfbc1-recomp when run from source (installing under
// bf1943-recomp/build/install). tree = the game's own tree, src = the shared one.
function paths(launcherDir, game = 'bf1943') {
  const g = kGames[game];
  if (!g) return null;
  for (const src of [path.join(path.dirname(launcherDir), 'src'), path.resolve(__dirname, '..')]) {
    if (fs.existsSync(path.join(src, 'tools', 'stfs_extract.py')) && fs.existsSync(path.join(src, 'game', 'CMakeLists.txt'))) {
      const release = path.basename(src) === 'src';
      const root = release ? path.dirname(src) : path.join(src, 'build', 'install');
      const tree = game === 'bf1943' ? src
        : release ? path.join(root, 'src-bfbc1') : path.resolve(src, '..', 'bfbc1-recomp');
      if (!fs.existsSync(path.join(tree, 'game', 'CMakeLists.txt'))) return null;
      return { root, src, tree, game: g, data: path.join(root, g.data), gameDir: path.join(root, g.gameDir) };
    }
  }
  return null;
}

function sha1(file) {
  return crypto.createHash('sha1').update(fs.readFileSync(file)).digest('hex');
}

// ---- the player's game next to the launcher ---------------------------------------
function readAt(fd, pos, len) {
  const b = Buffer.alloc(len);
  return b.subarray(0, fs.readSync(fd, b, 0, len, pos));
}
// XEX2 header facts: the title ID, version (BF1943: 0x106 = 1.06) and media ID of
// a default.xex, or null. Read from the bytes; nothing is executed or unpacked.
function xexInfo(buf) {
  if (!buf || buf.length < 0x20 || buf.toString('latin1', 0, 4) !== 'XEX2') return null;
  const n = buf.readUInt32BE(20);
  for (let i = 0; i < Math.min(n, 64); ++i) {
    const o = 0x18 + i * 8;
    if (o + 8 > buf.length) break;
    if (buf.readUInt32BE(o) !== 0x00040006) continue;  // EXECUTION_INFO
    const e = buf.readUInt32BE(o + 4);
    if (e + 16 > buf.length) return null;
    return { mediaId: buf.readUInt32BE(e), version: buf.readUInt32BE(e + 4), titleId: buf.readUInt32BE(e + 12) };
  }
  return null;
}
const versionText = (v) => `${v >>> 28}.${(v >>> 24) & 0xF}.${(v >>> 8) & 0xFFFF}.${v & 0xFF}`;
const mediaText = (v) => v.toString(16).toUpperCase().padStart(8, '0');
// Why a default.xex of the right game cannot be built: the ports' code addresses
// are for one build each, and Bad Company's Gold Edition, Platinum Hits and other
// regions (like BF1943 1.05) are different code.
function unsupportedBuild(g, info, h) {
  const build = info ? `version ${versionText(info.version)}, media ID ${mediaText(info.mediaId)}` : 'a different build';
  return `This is ${g.title} (${build}), but not ${g.expected}: other editions and regions (Gold Edition, `
    + `Platinum Hits, ...) contain different code and cannot be used. The file this port needs has SHA-1 `
    + `${g.sha1}; this one is ${h}.`;
}
// A disc image (XDVDFS, as tools/xiso_extract.py): default.xex in its root
// directory as { sha1, xex } (its bytes), or null. Tells Bad Company's disc from
// any other game's.
function isoXexInfo(file) {
  const fd = fs.openSync(file, 'r');
  try {
    for (const base of [0, 0xFD90000, 0x2080000, 0x18300000]) {
      const vd = readAt(fd, base + 32 * 2048, 28);
      if (vd.length < 28 || vd.toString('latin1', 0, 20) !== 'MICROSOFT*XBOX*MEDIA') continue;
      const dir = readAt(fd, base + vd.readUInt32LE(20) * 2048, vd.readUInt32LE(24));
      const stack = [0];
      const seen = new Set();
      while (stack.length) {
        const o = stack.pop() * 4;
        if (seen.has(o) || o + 14 > dir.length || dir.readUInt16LE(o) === 0xFFFF) continue;
        seen.add(o);
        const name = dir.toString('latin1', o + 14, o + 14 + dir[o + 13]);
        if (name.toLowerCase() === 'default.xex' && !(dir[o + 12] & 0x10)) {
          const xex = readAt(fd, base + dir.readUInt32LE(o + 4) * 2048, dir.readUInt32LE(o + 8));
          return { sha1: crypto.createHash('sha1').update(xex).digest('hex'), xex };
        }
        if (dir.readUInt16LE(o)) stack.push(dir.readUInt16LE(o));
        if (dir.readUInt16LE(o + 2)) stack.push(dir.readUInt16LE(o + 2));
      }
      return null;
    }
    return null;
  } finally {
    fs.closeSync(fd);
  }
}
// An Xbox 360 package (STFS): its title ID and version (0x106 = 1.06), or null.
function stfsInfo(file) {
  const fd = fs.openSync(file, 'r');
  try {
    const h = readAt(fd, 0, 0x364);
    if (h.length < 0x364 || !['CON ', 'LIVE', 'PIRS'].includes(h.toString('latin1', 0, 4))) return null;
    return { title: h.readUInt32BE(0x360), version: h.readUInt32BE(0x358) };
  } finally {
    fs.closeSync(fd);
  }
}
const kBf1943Title = 0x5841097E;
const foundCache = new Map();  // path|size|mtime -> what it is
function identify(file, st) {
  const key = `${file}|${st.size}|${st.mtimeMs}`;
  if (!foundCache.has(key)) {
    let what = null;
    try {
      if (/\.iso$/i.test(file)) {
        const disc = isoXexInfo(file);
        if (disc) {
          if (disc.sha1 === kGames.bfbc1.sha1) what = { game: 'bfbc1' };
          else {
            const x = xexInfo(disc.xex);
            if (x && x.titleId === kGames.bfbc1.titleId)
              what = { game: 'bfbc1', wrong: unsupportedBuild(kGames.bfbc1, x, disc.sha1) };
          }
        }
      } else if (path.basename(file).toLowerCase() === 'default.xex') {
        const h = sha1(file);
        what = h === kGames.bfbc1.sha1 ? { game: 'bfbc1' } : h === kGames.bf1943.sha1 ? { game: 'bf1943' }
          : kGames.bf1943.wrongSha1[h] ? { game: 'bf1943', wrong: kGames.bf1943.wrongSha1[h] } : null;
        if (!what) {
          const x = xexInfo(fs.readFileSync(file));
          if (x && x.titleId === kGames.bfbc1.titleId)
            what = { game: 'bfbc1', wrong: unsupportedBuild(kGames.bfbc1, x, h) };
        }
      } else if (st.size > 1 << 20) {
        const info = stfsInfo(file);
        if (info && info.title === kBf1943Title)
          what = info.version === 0x106 ? { game: 'bf1943' } : { game: 'bf1943', wrong: kGames.bf1943.wrongSha1[
            '1c1f22606fa1eff15bf0409214279118dc805c28'] };
      }
    } catch { /* unreadable: not it */ }
    foundCache.set(key, what);
  }
  return foundCache.get(key);
}
// The game's files in dir (the launcher's folder): a disc image or package
// there, or default.xex in a folder there. { path } or { wrong: why } or null.
function findGameFiles(dir, game) {
  if (!dir) return null;
  let names = [];
  try { names = fs.readdirSync(dir); } catch { return null; }
  let wrong = null;
  for (const n of names) {
    const f = path.join(dir, n);
    let st;
    try { st = fs.statSync(f); } catch { continue; }
    const candidates = st.isDirectory() ? [path.join(f, 'default.xex')] : [f];
    for (const c of candidates) {
      let cs = st;
      if (c !== f) { try { cs = fs.statSync(c); } catch { continue; } }
      const what = identify(c, cs);
      if (!what || what.game !== game) continue;
      if (!what.wrong) return { path: c };
      wrong = wrong || { wrong: `${path.basename(c)}: ${what.wrong}` };
    }
  }
  return wrong;
}
// Why this default.xex cannot be used for game, or null (the setup step; the
// launcher's own look-around is identify/findGameFiles).
function checkDefaultXex(game, xex) {
  const g = kGames[game];
  const h = sha1(xex);
  if (g.wrongSha1[h]) return g.wrongSha1[h];
  if (h === g.sha1) return null;
  const info = xexInfo(fs.readFileSync(xex));
  if (g.titleId && info && info.titleId === g.titleId) return unsupportedBuild(g, info, h);
  return `This default.xex is not ${g.expected} (SHA-1 ${h}).`;
}

// ---- tools ------------------------------------------------------------------------
const PF = process.env.ProgramFiles || 'C:\\Program Files';
const PF86 = process.env['ProgramFiles(x86)'] || 'C:\\Program Files (x86)';
const LOCAL = process.env.LOCALAPPDATA || path.join(os.homedir(), 'AppData', 'Local');
const firstExisting = (list) => list.find((p) => p && fs.existsSync(p)) || null;
const globDir = (dir, re) => {
  try { return fs.readdirSync(dir).filter((n) => re.test(n)).sort().reverse().map((n) => path.join(dir, n)); }
  catch { return []; }
};

function findTools() {
  const t = {};
  t.clang = firstExisting([path.join(PF, 'LLVM', 'bin', 'clang-cl.exe')]);
  t.cmake = firstExisting([path.join(PF, 'CMake', 'bin', 'cmake.exe')]);
  t.ninja = firstExisting([
    path.join(LOCAL, 'Microsoft', 'WinGet', 'Links', 'ninja.exe'),
    ...globDir(path.join(LOCAL, 'Microsoft', 'WinGet', 'Packages'), /^Ninja-build\.Ninja/).map((d) => path.join(d, 'ninja.exe')),
    path.join(PF, 'CMake', 'bin', 'ninja.exe'),
  ]);
  t.python = firstExisting([
    ...globDir(path.join(LOCAL, 'Programs', 'Python'), /^Python3\d+$/).map((d) => path.join(d, 'python.exe')),
    ...globDir(PF, /^Python3\d+$/).map((d) => path.join(d, 'python.exe')),
    ...globDir('C:/', /^Python3\d+$/).map((d) => path.join(d, 'python.exe')),
    // On PATH (not the Microsoft Store placeholder in WindowsApps).
    ...(process.env.PATH || '').split(';').filter((d) => d && !/WindowsApps/i.test(d))
      .map((d) => path.join(d, 'python.exe')),
  ]);
  const vswhere = path.join(PF86, 'Microsoft Visual Studio', 'Installer', 'vswhere.exe');
  t.vs = null;
  if (fs.existsSync(vswhere)) {
    try {
      const out = execFileSync(vswhere, ['-latest', '-products', '*', '-requires',
        'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath'], { encoding: 'utf8' }).trim();
      const vcvars = out && path.join(out.split(/\r?\n/)[0], 'VC', 'Auxiliary', 'Build', 'vcvars64.bat');
      if (vcvars && fs.existsSync(vcvars)) t.vs = vcvars;
    } catch { /* not installed */ }
  }
  t.vulkan = firstExisting([process.env.VULKAN_SDK, ...globDir('C:\\VulkanSDK', /^\d/)]);
  if (t.vulkan && !fs.existsSync(path.join(t.vulkan, 'Include', 'vulkan', 'vulkan.h'))) t.vulkan = null;
  return t;
}

const kWinget = {
  clang: ['--id', 'LLVM.LLVM'],
  cmake: ['--id', 'Kitware.CMake'],
  ninja: ['--id', 'Ninja-build.Ninja'],
  python: ['--id', 'Python.Python.3.12'],
  vs: ['--id', 'Microsoft.VisualStudio.2022.BuildTools', '--override',
       '--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended'],
  vulkan: ['--id', 'KhronosGroup.VulkanSDK'],
};
const kToolNames = {
  clang: 'LLVM (clang)', cmake: 'CMake', ninja: 'Ninja', python: 'Python',
  vs: 'Visual Studio C++ build tools', vulkan: 'Vulkan SDK',
};

// ---- running things -------------------------------------------------------------------
// sink(line), if given, gets every line (the build's full log), onLine the ones shown.
// winget: already installed and no newer version (exit 0x8A15002B): not a failure.
function wingetInstall(args, log) {
  return run('winget', ['install', '-e', '--accept-package-agreements', '--accept-source-agreements', ...args], {}, log)
    .catch((e) => { if (String(e.message).includes('exit 2316632107')) return; throw e; });
}

function run(cmd, args, opts, onLine, sink) {
  return new Promise((resolve, reject) => {
    const p = spawn(cmd, args, { windowsHide: true, ...opts });
    let tail = [];
    const feed = (buf) => {
      for (const line of buf.toString().split(/\r?\n/)) {
        if (!line.trim()) continue;
        if (sink) sink(line);
        tail.push(line);
        if (tail.length > 30) tail.shift();
        onLine(line);
      }
    };
    p.stdout && p.stdout.on('data', feed);
    p.stderr && p.stderr.on('data', feed);
    p.on('error', reject);
    p.on('exit', (code) => (code === 0 ? resolve() : reject(new Error(`${path.basename(cmd)} failed (exit ${code}):\n` + tail.slice(-8).join('\n')))));
  });
}

// A clean packaged release has no game-derived config or jump tables.
// Generate them from the player's validated copy using the bundled native tools.
async function prepareRecompile(p, game, tools, log, runCommand = run) {
  const gen = path.join(p.tree, 'generated');
  const cfgIn = path.join(gen, p.game.config);
  const tables = path.join(gen, 'analysis', game + '_switch_tables_all.toml');
  const bin = path.join(p.src, 'tools', 'bin');
  const rt = path.join(p.src, 'build', 'recomp-tools');
  const recomp = firstExisting([path.join(bin, 'XenonRecomp.exe'),
    path.join(rt, 'XenonRecomp', 'XenonRecomp', 'XenonRecomp.exe'),
    path.join(p.src, 'build', 'xenonrecomp-clang', 'XenonRecomp', 'XenonRecomp.exe')]);
  const context = path.join(p.src, 'thirdparty', 'XenonRecomp', 'XenonUtils', 'ppc_context.h');
  if (!recomp) throw new Error('XenonRecomp.exe is missing from the build files.');
  fs.mkdirSync(gen, { recursive: true });
  const xex = path.join(p.data, 'default.xex');
  if (!fs.existsSync(cfgIn) || !fs.existsSync(tables)) {
    const analyse = firstExisting([path.join(bin, 'XenonAnalyse.exe'),
      path.join(rt, 'XenonRecomp', 'XenonAnalyse', 'XenonAnalyse.exe')]);
    const dump = firstExisting([path.join(bin, 'xex_dump.exe'), path.join(rt, 'xex_dump.exe')]);
    if (!analyse || !dump) throw new Error('Configuration tools are missing from the build files. Download the latest launcher.');
    const generator = path.join(p.src, 'tools', 'make_recomp_config.py');
    log('Preparing the recompiler configuration from your game files…');
    try {
      await runCommand(tools.python, ['-I', generator, '--title', game, '--xex', xex,
        '--gen', gen, '--analyse', analyse, '--recomp', recomp, '--xex-dump', dump,
        '--ppc-context', context], {}, log);
      if (!fs.existsSync(cfgIn) || !fs.existsSync(tables) ||
          !fs.existsSync(path.join(gen, 'ppc', 'ppc_recomp_shared.h'))) {
        throw new Error('The recompiler configuration was not generated completely.');
      }
    } catch (e) {
      // The generator writes the config before it finishes; never reuse an incomplete result.
      fs.rmSync(cfgIn, { force: true });
      throw e;
    }
    return; // make_recomp_config.py already recompiles the game.
  }
  const cfg = fs.readFileSync(cfgIn, 'utf8').replace(/^file_path = ".*"$/m,
    () => 'file_path = "' + xex.replace(/\\/g, '/') + '"');
  const cfgOut = path.join(gen, p.game.config.replace('.toml', '.local.toml'));
  fs.writeFileSync(cfgOut, cfg);
  fs.mkdirSync(path.join(gen, 'ppc'), { recursive: true });
  let n = 0;
  const header = path.relative(gen, context).split(path.sep).join('/');
  await runCommand(recomp, [path.basename(cfgOut), header], { cwd: gen },
    (line) => { if (++n % 200 === 0) log(line); });
}

// ---- the steps ----------------------------------------------------------------------
function status(launcherDir, game, searchDir) {
  const p = paths(launcherDir, game);
  if (!p) return { ok: false, error: 'The build files (src folder) are missing next to the launcher.' };
  const tools = findTools();
  return {
    ok: true,
    gameFiles: fs.existsSync(path.join(p.data, 'default.xex')),
    built: fs.existsSync(path.join(p.gameDir, p.game.exe)),
    found: findGameFiles(searchDir, game),
    tools: Object.fromEntries(Object.keys(kToolNames).map((k) => [k, !!tools[k]])),
  };
}

// send({step, state: 'run'|'done'|'fail', text}) and send({log}), send({progress: 0-1})
async function setup(launcherDir, game, gamePath, send) {
  const p = paths(launcherDir, game);
  if (!p) throw new Error('The build files (src folder) are missing next to the launcher.');
  const log = (line) => send({ log: line });
  const step = async (name, text, fn) => {
    send({ step: name, state: 'run', text });
    try {
      await fn();
      send({ step: name, state: 'done' });
    } catch (e) {
      send({ step: name, state: 'fail', text: e.message });
      throw e;
    }
  };
  let tools = findTools();

  // 1. Game files.
  await step('game', 'Copying your game files…', async () => {
    const xex = path.join(p.data, 'default.xex');
    if (gamePath) {
      fs.mkdirSync(p.data, { recursive: true });
      if (path.basename(gamePath).toLowerCase() === 'default.xex') {
        log(`Copying ${path.dirname(gamePath)}`);
        fs.cpSync(path.dirname(gamePath), p.data, { recursive: true });
      } else {
        // An Xbox 360 package (BF1943) or disc image (Bad Company): unpack it (needs Python).
        if (!tools.python) {
          log('Installing Python to unpack the game…');
          await wingetInstall(kWinget.python, log);
          tools = findTools();
        }
        log(`Unpacking ${gamePath}`);
        let n = 0;  // a disc has thousands of files: every 50th is shown
        await run(tools.python, ['-I', path.join(p.src, 'tools', p.game.unpacker), gamePath, p.data], {},
          (line) => { if (game !== 'bfbc1' || ++n % 50 === 0) log(line); });
      }
    }
    if (!fs.existsSync(xex)) throw new Error('No default.xex found in the game files.');
    const why = checkDefaultXex(game, xex);
    if (why) throw new Error(why);
  });

  // 2. Build tools.
  await step('tools', 'Installing the build tools (this can take a while)…', async () => {
    for (const k of Object.keys(kToolNames)) {
      if (tools[k]) continue;
      log(`Installing ${kToolNames[k]}… (Windows may ask for permission)`);
      await wingetInstall(kWinget[k], log)
        .catch((e) => { throw new Error(`Could not install ${kToolNames[k]}: ${e.message}`); });
      tools = findTools();
    }
    const missing = Object.keys(kToolNames).filter((k) => !tools[k]);
    if (missing.length) throw new Error('Still missing: ' + missing.map((k) => kToolNames[k]).join(', ') + '. Restart the launcher and try again.');
  });

  // 3. Generate or reuse the user's config, then recompile.
  await step('recompile', 'Recompiling the game code…', () => prepareRecompile(p, game, tools, log));

  // 4. Build.
  await step('build', 'Building the game (about 20-60 minutes)…', async () => {
    const bat = path.join(p.tree, 'build', 'launcher_build.bat');
    fs.mkdirSync(path.dirname(bat), { recursive: true });
    const q = (s) => `"${s}"`;
    fs.writeFileSync(bat, [
      '@echo off',
      `call ${q(tools.vs)} >nul 2>&1 || exit /b 1`,
      `set "VULKAN_SDK=${tools.vulkan}"`,
      `set "PATH=${path.dirname(tools.ninja)};${path.dirname(tools.cmake)};${path.dirname(tools.python)};%PATH%"`,
      `cd /d ${q(p.tree)}`,
      `cmake -S game -B build\\game -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_C_COMPILER=${tools.clang.replace(/\\/g, '/')}" "-DCMAKE_CXX_COMPILER=${tools.clang.replace(/\\/g, '/')}"` +
        // Bad Company's tree builds with the shared code from src.
        (p.tree !== p.src ? ` "-DROOT=${p.src.replace(/\\/g, '/')}"` : '') + ' || exit /b 1',
      'cmake --build build\\game || exit /b 1',
    ].join('\r\n'));
    // All of the output goes to <root>/logs/build-<game>.log; a failure shows the
    // first FAILED: line and the first errors from it (ninja's own last line,
    // "build stopped: subcommand failed.", says nothing), and where the log is.
    const blog = openBuildLog(p.root, game);
    log(`Build log: ${blog.path}`);
    try {
      await run('cmd.exe', ['/d', '/c', bat], {}, (line) => {
        const m = /^\[(\d+)\/(\d+)\]/.exec(line);
        if (m) send({ progress: Number(m[1]) / Number(m[2]) });
        if (!m || Number(m[1]) % 25 === 0) log(line.length > 160 ? line.slice(0, 160) + '…' : line);
      }, blog.write);
    } catch (e) {
      blog.write(e.message);
      throw new Error('The build failed.\n' + blog.explain());
    }
    blog.close();
    const built = path.join(p.tree, 'build', 'game');
    fs.mkdirSync(p.gameDir, { recursive: true });
    fs.copyFileSync(path.join(built, p.game.exe), path.join(p.gameDir, p.game.exe));
    // The launcher version it was built for (main.js: an older one asks for UPDATE).
    if (module.exports.version) fs.writeFileSync(path.join(p.gameDir, '.built-version'), module.exports.version);
    // FSR 3 (AMD's signed DLLs, loaded at run time) and DLSS (NVIDIA's).
    for (const f of ['pbr_shaders.txt', 'amd_fidelityfx_loader_vk.dll', 'amd_fidelityfx_upscaler_vk.dll',
                     'amd_fidelityfx_framegeneration_vk.dll', 'nvngx_dlss.dll']) {
      if (fs.existsSync(path.join(built, f))) fs.copyFileSync(path.join(built, f), path.join(p.gameDir, f));
    }
    if (fs.existsSync(path.join(built, 'fonts'))) fs.cpSync(path.join(built, 'fonts'), path.join(p.gameDir, 'fonts'), { recursive: true });
    // The bots' navigation tool (tools/navgen, in the shared tree's build/navgen,
    // also put next to the exe): tools/make_navs.py makes each map's meshes with
    // it on this PC. Without it the game still runs (its bots without routes).
    try {
      await buildNavgen(p, tools, log);
      fs.copyFileSync(path.join(p.src, 'build', 'navgen', 'navgen.exe'), path.join(p.gameDir, 'navgen.exe'));
    } catch (e) {
      log(`The bots' navigation tool (navgen) did not build: ${e.message}`);
    }
  });
}

// tools/navgen with the same compiler (a small program: seconds).
async function buildNavgen(p, tools, log) {
  const bat = path.join(p.src, 'build', 'launcher_navgen.bat');
  fs.mkdirSync(path.dirname(bat), { recursive: true });
  const clang = tools.clang.replace(/\\/g, '/');
  fs.writeFileSync(bat, [
    '@echo off',
    `call "${tools.vs}" >nul 2>&1 || exit /b 1`,
    `set "PATH=${path.dirname(tools.ninja)};${path.dirname(tools.cmake)};%PATH%"`,
    `cd /d "${p.src}"`,
    `cmake -S tools\\navgen -B build\\navgen -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_CXX_COMPILER=${clang}" || exit /b 1`,
    'cmake --build build\\navgen || exit /b 1',
  ].join('\r\n'));
  log('Building the bots\' navigation tool (navgen)…');
  await run('cmd.exe', ['/d', '/c', bat], {}, (line) => { if (/error/i.test(line)) log(line); });
}

// Bad Company's main menu with the PC SETTINGS row (tools/bc_menu_patch.py,
// on the player's own game files): written once into <userDir>/override.
// Resolves to an error message, or null when it is there or was made.
function patchMenu(launcherDir, gameData, userDir) {
  const out = path.join(userDir, 'override', 'dist', 'xenon', 'menu', 'main', 'mainmenu-00.fbrb');
  if (fs.existsSync(out)) return Promise.resolve(null);
  const p = paths(launcherDir, 'bfbc1');
  const script = p && path.join(p.tree, 'tools', 'bc_menu_patch.py');
  const python = findTools().python;
  if (!script || !fs.existsSync(script) || !python) return Promise.resolve('The PC SETTINGS menu patch needs Python and bc_menu_patch.py.');
  return new Promise((resolve) => {
    const r = spawn(python, ['-I', script, '--game', gameData, '--user', userDir], { windowsHide: true, stdio: 'ignore' });
    r.once('error', (e) => resolve(e.message));
    r.once('exit', (code) => resolve(code === 0 ? null : `bc_menu_patch.py failed (${code}).`));
  });
}

module.exports = { paths, findGameFiles, checkDefaultXex, status, setup, patchMenu, findTools, buildNavgen, prepareRecompile,
  kToolNames, kGames };
