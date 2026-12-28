// Run with node --test launcher/tests/setup_linux_test.js (no root required).
const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { dependencyCommand } = require('../setup_linux');
const script = fs.readFileSync(path.join(__dirname, '../../build_linux.sh'), 'utf8');
for (const [distro, kind, cmd, bootstrap] of [
  ['ID=ubuntu', 'APT', ['/usr/bin/apt-get', 'install', '-y'], 'python3'],
  ['ID=linuxmint\nID_LIKE="ubuntu debian"', 'APT', ['/usr/bin/apt-get', 'install', '-y'], 'python3'],
  ['ID=fedora', 'DNF', ['/usr/bin/dnf', 'install', '-y'], 'python3'],
  ['ID=rocky\nID_LIKE="rhel centos fedora"', 'DNF', ['/usr/bin/dnf', 'install', '-y'], 'python3'],
  ['ID=arch', 'PAC', ['/usr/bin/pacman', '-S', '--needed', '--noconfirm'], 'python'],
]) {
  test(distro, () => {
    const packages = ['BASE', 'CLIENT'].flatMap(s => script.match(new RegExp('^' + kind + '_' + s + '="([^"]+)"', 'm'))[1].split(' '));
    assert.deepEqual(dependencyCommand(distro), [...cmd, ...packages]);
    assert.deepEqual(dependencyCommand(distro, true), [...cmd, 'bash', bootstrap]);
  });
}
test('unsupported distro and untrusted os-release strings never select an executable', () => {
  assert.equal(dependencyCommand('ID=opensuse'), null);
  assert.equal(dependencyCommand('ID="$(touch /tmp/test)"'), null);
  assert.equal(dependencyCommand('ID=unknown\nOTHER=ubuntu'), null);
});

test('SteamOS never selects a privileged package manager', () => {
  for (const id of ['ID=steamos\\nID_LIKE=arch', 'ID="steamos"\\nID_LIKE=arch']) {
    const osRelease = id.replace('\\n', '\n');
    assert.equal(dependencyCommand(osRelease), null);
    assert.equal(dependencyCommand(osRelease, true), null);
  }
});
