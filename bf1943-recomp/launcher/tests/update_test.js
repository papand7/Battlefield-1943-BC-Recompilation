const test = require('node:test');
const assert = require('node:assert/strict');
const { releaseAsset } = require('../update');
const win = { name: 'BattlefieldLauncher-0.4.4.exe' };
const linux = { name: 'BattlefieldLauncher-0.4.4-x86_64.AppImage' };
const release = { assets: [win, linux, { name: 'BattlefieldServer-0.4.4.tar.gz' }] };
test('platform-specific update selection', () => {
  assert.equal(releaseAsset(release, 'linux'), linux);
  assert.equal(releaseAsset(release, 'win32'), win);
  assert.equal(releaseAsset(release, 'darwin'), null);
  assert.equal(releaseAsset({ assets: [win] }, 'linux'), null);
});
