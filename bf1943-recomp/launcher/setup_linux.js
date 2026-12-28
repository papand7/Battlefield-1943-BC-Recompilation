// First-run setup on Linux, run by the launcher in place of setup.js (the same
// steps the window shows: game files, build tools, recompile, build). The game
// files are found and checked as on Windows (setup.js); the rest is
// build_linux.sh, which checks the packages, builds XenonRecomp, recompiles,
// builds the shaders and the game with clang. Missing packages are installed
// with the distribution's package manager through pkexec (the system asks for
// the password), then the build runs again. Both games: Bad Company is
// build_linux.sh --bfbc1 (its tree, src-bfbc1, with the shared code from src).
const { spawn } = require('child_process');
const fs = require('fs');
const path = require('path');
const base = require('./setup');
const { openBuildLog } = require('./buildlog');

// Per game: the exe and the build's folder under <root> (the game's folder,
// setup.js's gameDir: game, game-bfbc1).
const kGame = {
  bf1943: { exe: 'bf1943', buildOut: 'build-linux', args: [] },
  bfbc1: { exe: 'bfbc1', buildOut: 'build-linux-bfbc1', args: ['--bfbc1'] },
};

const onPath = (cmd) => (process.env.PATH || '').split(':').some((d) => {
  try { fs.accessSync(path.join(d, cmd), fs.constants.X_OK); return true; } catch { return false; }
});

function findTools() {
  return { python: onPath('python3') ? 'python3' : null, bash: onPath('bash') ? 'bash' : null };
}

// The game's folder (main.js finds the exe there) and the build's own.
function paths(launcherDir, game) {
  const p = kGame[game] && base.paths(launcherDir, game);
  return p && { ...p, linux: kGame[game], out: path.join(p.root, kGame[game].buildOut) };
}

function status(launcherDir, game, searchDir) {
  const p = paths(launcherDir, game);
  if (!p) return { ok: false, error: 'The build files (src folder) are missing next to the launcher.' };
  if (!fs.existsSync(path.join(p.src, 'build_linux.sh'))) return { ok: false, error: 'build_linux.sh is missing from the build files.' };
  const tools = findTools();
  return {
    ok: true,
    gameFiles: fs.existsSync(path.join(p.data, 'default.xex')),
    built: fs.existsSync(path.join(p.gameDir, p.linux.exe)),
    found: base.findGameFiles(searchDir, game),
    tools: { python: !!tools.python, bash: !!tools.bash },
  };
}

// Runs a program; every output line to onLine. Resolves to the exit code.
function run(cmd, args, opts, onLine) {
  return new Promise((resolve, reject) => {
    const p = spawn(cmd, args, opts);
    // Keep stdout and stderr separate: chunks can arrive interleaved.
    const remainders = ['', ''];
    for (const [i, stream] of [p.stdout, p.stderr].entries()) {
      stream.setEncoding('utf8');
      stream.on('data', (chunk) => {
        const lines = (remainders[i] + chunk).split(/\r?\n/);
        remainders[i] = lines.pop();
        for (const line of lines) if (line.trim()) onLine(line);
      });
    }
    p.on('error', reject);
    p.on('close', (code) => {
      for (const rest of remainders) if (rest.trim()) onLine(rest);
      resolve(code);
    });
  });
}

// Keep the privileged command independent of build output and the user's PATH.
// The package lists mirror build_linux.sh's client dependency lists.
const kPackages = {
  apt: ["clang","cmake","ninja-build","python3","python3-venv","pkg-config","build-essential","glslang-tools","spirv-tools","libvulkan-dev","libx11-dev","libx11-xcb-dev","libxcb1-dev","libxext-dev","libxrandr-dev","libxcursor-dev","libxi-dev","libxss-dev","libxfixes-dev","libxkbcommon-dev","libwayland-dev","wayland-protocols","libdecor-0-dev","libasound2-dev","libpulse-dev","libpipewire-0.3-dev","libudev-dev","libdbus-1-dev"],
  dnf: ["clang","cmake","ninja-build","python3","pkgconf-pkg-config","gcc-c++","glslang","spirv-tools","vulkan-headers","vulkan-loader-devel","libX11-devel","libxcb-devel","libXext-devel","libXrandr-devel","libXcursor-devel","libXi-devel","libXScrnSaver-devel","libXfixes-devel","libxkbcommon-devel","wayland-devel","wayland-protocols-devel","libdecor-devel","alsa-lib-devel","pulseaudio-libs-devel","pipewire-devel","systemd-devel","dbus-devel"],
  pacman: ["clang","cmake","ninja","python","pkgconf","base-devel","glslang","spirv-tools","vulkan-headers","vulkan-icd-loader","libx11","libxcb","libxext","libxrandr","libxcursor","libxi","libxss","libxfixes","libxkbcommon","wayland","wayland-protocols","libdecor","alsa-lib","libpulse","pipewire","systemd-libs","dbus"],
};
const kManagers = {
  apt: ['/usr/bin/apt-get', 'install', '-y'],
  dnf: ['/usr/bin/dnf', 'install', '-y'],
  pacman: ['/usr/bin/pacman', '-S', '--needed', '--noconfirm'],
};

function isSteamOS(osRelease) {
  return /^ID\s*=\s*["']?steamos["']?\s*$/im.test(osRelease);
}
function distroManager(osRelease) {
  // SteamOS is immutable; do not invoke pacman on the host.
  if (isSteamOS(osRelease)) return null;
  const values = {};
  for (const line of osRelease.split(/\r?\n/)) {
    const m = /^(ID|ID_LIKE)=(.*)$/.exec(line);
    if (m) values[m[1]] = m[2].trim().replace(/^["']|["']$/g, '').toLowerCase().split(/\s+/);
  }
  const family = (ids) => {
    if (ids.some((v) => ['debian', 'ubuntu'].includes(v))) return 'apt';
    if (ids.some((v) => ['fedora', 'rhel', 'centos'].includes(v))) return 'dnf';
    if (ids.includes('arch')) return 'pacman';
    return null;
  };
  return family(values.ID || []) || family(values.ID_LIKE || []);
}

function dependencyCommand(osRelease, bootstrap = false) {
  const manager = distroManager(osRelease);
  if (!manager) return null;
  const packages = bootstrap ? ['bash', manager === 'pacman' ? 'python' : 'python3'] : kPackages[manager];
  return [...kManagers[manager], ...packages];
}

function readOSRelease() {
  let osRelease = '';
  try { osRelease = fs.readFileSync('/etc/os-release', 'utf8'); }
  catch { try { osRelease = fs.readFileSync('/usr/lib/os-release', 'utf8'); } catch { /* unknown distro */ } }
  return osRelease;
}

async function installDependencies(bootstrap, log) {
  const osRelease = process.platform === 'linux' ? readOSRelease() : '';
  if (isSteamOS(osRelease)) {
    const apt = dependencyCommand('ID=ubuntu', false).join(' ');
    throw new Error('SteamOS uses an immutable system. Keep it read-only; do not install packages on the host. ' +
      'In Desktop Mode use an existing Distrobox Ubuntu 24.04 container, or create one with:\n' +
      '  distrobox create --name battlefield-build --image ubuntu:24.04\n' +
      '  distrobox enter battlefield-build\n' +
      'Inside the container: sudo apt-get update && sudo ' + apt +
      '\nRun the launcher from that container (AppImage --appimage-extract-and-run if FUSE is unavailable), then retry INSTALL. ' +
      'Use the same container to run the games.');
  }
  const install = process.platform === 'linux' ? dependencyCommand(osRelease, bootstrap) : null;
  if (!install) throw new Error('Automatic package installation is not supported on this system. Install the missing tools using your system package manager, then press INSTALL again.');
  const manual = 'Run this in a terminal, then press INSTALL again:\n  sudo ' + install.join(' ');
  for (const executable of ['/usr/bin/pkexec', install[0]]) {
    try { fs.accessSync(executable, fs.constants.X_OK); }
    catch { throw new Error(executable + ' is unavailable. ' + manual); }
  }
  log('Installing required packages: ' + install.join(' '));
  log('Approve the system administrator authentication prompt to continue.');
  // No shell, no arbitrary arguments taken from logs. Only the package manager
  // is elevated; recompilation and all other launcher steps stay unprivileged.
  const rc = await run('/usr/bin/pkexec', install, { cwd: '/' }, log)
    .catch((e) => { throw new Error(e.message + '\n' + manual); });
  if (rc !== 0) throw new Error('Package installation failed or was cancelled (exit ' + rc + ').\n' + manual);
}

// build_linux.sh's steps on the window's four (its own check of the game files
// is after the packages': shown as part of the tools step).
const kStepOf = { check: 'tools', game: 'tools', tools: 'tools', config: 'recompile', recompile: 'recompile',
  shaders: 'build', configure: 'build', build: 'build', install: 'build' };
const kOrder = ['game', 'tools', 'recompile', 'build'];

// send({step, state: 'run'|'done'|'fail', text}) and send({log}), send({progress: 0-1})
async function setup(launcherDir, game, gamePath, send) {
  const p = paths(launcherDir, game);
  if (!p) throw new Error('The build files (src folder) are missing next to the launcher.');
  const log = (line) => send({ log: line });
  let tools = findTools();
  if (!tools.bash || !tools.python) {
    send({ step: 'tools', state: 'run', text: 'Installing Python and bash…' });
    try {
      await installDependencies(true, log);
      tools = findTools();
      if (!tools.bash || !tools.python) throw new Error('Python 3 or bash is still not available on PATH. Restart the launcher and try again.');
    } catch (e) {
      send({ step: 'tools', state: 'fail', text: e.message });
      throw e;
    }
  }

  // 1. Game files (as setup.js): a folder with default.xex copied, a package unpacked.
  send({ step: 'game', state: 'run', text: 'Copying your game files…' });
  try {
    if (gamePath) {
      fs.mkdirSync(p.data, { recursive: true });
      if (path.basename(gamePath).toLowerCase() === 'default.xex') {
        log(`Copying ${path.dirname(gamePath)}`);
        fs.cpSync(path.dirname(gamePath), p.data, { recursive: true });
      } else {
        log(`Unpacking ${gamePath}`);
        let n = 0;  // (a disc has thousands of files: every 50th is shown)
        const code = await run(tools.python, ['-I', path.join(p.src, 'tools', p.game.unpacker), gamePath, p.data], {},
          (line) => { if (game !== 'bfbc1' || ++n % 50 === 0) log(line); });
        if (code !== 0) throw new Error(`Unpacking the game failed (exit ${code}).`);
      }
    }
    const xex = path.join(p.data, 'default.xex');
    if (!fs.existsSync(xex)) throw new Error('No default.xex found in the game files.');
    // The one build each game's recompiler config is for (as setup.js, with
    // the build facts from the XEX header for an unsupported copy).
    const why = base.checkDefaultXex(game, xex);
    if (why) throw new Error(why);
  } catch (e) {
    send({ step: 'game', state: 'fail', text: e.message });
    throw e;
  }
  send({ step: 'game', state: 'done' });

  // 2-4. build_linux.sh (again once after installing missing packages). Its whole
  // output goes to <root>/logs/build-<game>.log.
  const blog = openBuildLog(p.root, game);
  log(`Build log: ${blog.path}`);
  for (let attempt = 0; ; ++attempt) {
    let current = null, lastError = '';
    const enter = (step) => {
      if (step === current || kOrder.indexOf(step) < kOrder.indexOf(current)) return;  // (forward only)
      for (const s of kOrder.slice(kOrder.indexOf(current) + 1, kOrder.indexOf(step))) send({ step: s, state: 'done' });
      if (current) send({ step: current, state: 'done' });
      current = step;
      send({ step, state: 'run', text: { tools: 'Checking and building the build tools…', recompile: 'Recompiling the game code…',
        build: 'Building the game (about 10-60 minutes)…' }[step] });
    };
    const code = await run('bash', [path.join(p.src, 'build_linux.sh'), '--game', p.data, '--out', p.out,
      ...p.linux.args, ...(game === 'bfbc1' ? ['--bc-tree', p.tree] : [])], { cwd: p.src },
      (line) => {
        blog.write(line);
        const m = /^progress (\w+) (\d+) (\d+)$/.exec(line);
        if (m) {
          if (kStepOf[m[1]]) enter(kStepOf[m[1]]);
          if (m[1] === 'build' && +m[3] > 1) send({ progress: +m[2] / +m[3] });
          return;
        }
        if (line.startsWith('error: ')) lastError = line.slice(7);
        log(line.length > 160 ? line.slice(0, 160) + '…' : line);
      });
    if (code === 0) {
      if (current) send({ step: current, state: 'done' });
      blog.close();
      break;
    }
    if (attempt === 0 && current === 'tools' && process.platform === 'linux'
        && lastError === 'missing build tools or libraries (see above)') {
      try {
        await installDependencies(false, (line) => { blog.write(line); log(line); });
        continue;
      } catch (e) {
        blog.write(e.message);
        blog.close();
        send({ step: 'tools', state: 'fail', text: e.message });
        throw e;
      }
    }
    // The compiler's own log (<out>/logs/build.log) is added to ours: the first FAILED: line
    // and the first errors from it, not ninja's last line.
    try { blog.write(`----- ${path.join(p.out, 'logs', 'build.log')}`); for (const l of fs.readFileSync(path.join(p.out, 'logs', 'build.log'), 'utf8').split(/\r?\n/)) blog.write(l); } catch { /* no such log: the step failed before it */ }
    const e = new Error((lastError || `build_linux.sh failed (exit ${code})`) + '\n' + blog.explain());
    send({ step: current || 'tools', state: 'fail', text: e.message });
    throw e;
  }

  // The game next to the launcher's folders, with the version it was built for.
  fs.mkdirSync(p.gameDir, { recursive: true });
  fs.cpSync(path.join(p.out, 'game'), p.gameDir, { recursive: true, force: true });
  if (module.exports.version) fs.writeFileSync(path.join(p.gameDir, '.built-version'), module.exports.version);
}

// Bad Company's PC SETTINGS menu patch (as setup.js, with python3).
function patchMenu(launcherDir, gameData, userDir) {
  const out = path.join(userDir, 'override', 'dist', 'xenon', 'menu', 'main', 'mainmenu-00.fbrb');
  if (fs.existsSync(out)) return Promise.resolve(null);
  const p = paths(launcherDir, 'bfbc1');
  const script = p && path.join(p.tree, 'tools', 'bc_menu_patch.py');
  if (!script || !fs.existsSync(script) || !findTools().python) return Promise.resolve('The PC SETTINGS menu patch needs python3 and bc_menu_patch.py.');
  return new Promise((resolve) => {
    const r = spawn('python3', ['-I', script, '--game', gameData, '--user', userDir], { stdio: 'ignore' });
    r.once('error', (e) => resolve(e.message));
    r.once('exit', (code) => resolve(code === 0 ? null : `bc_menu_patch.py failed (${code}).`));
  });
}

module.exports = { status, setup, patchMenu, findTools, kToolNames: { python: 'Python 3', bash: 'bash' },
  kGames: base.kGames, dependencyCommand };
