// Run with node --test tests/setup_windows_test.js; no game data required.
const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const {prepareRecompile, kGames} = require('../setup');
function fixture(t, game) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'BF clean install '));
  t.after(() => fs.rmSync(root, {recursive: true, force: true}));
  const src = path.join(root, 'src');
  const tree = game === 'bf1943' ? src : path.join(root, 'src-bfbc1');
  const data = path.join(root, 'original', game);
  const bin = path.join(src, 'tools', 'bin');
  fs.mkdirSync(bin, {recursive: true});
  for (const f of ['XenonRecomp.exe','XenonAnalyse.exe','xex_dump.exe']) {
    fs.writeFileSync(path.join(bin, f), 'synthetic fixture');
  }
  const gen = path.join(tree, 'generated');
  const cfg = path.join(gen, kGames[game].config);
  const tables = path.join(gen, 'analysis', game + '_switch_tables_all.toml');
  const shared = path.join(gen, 'ppc', 'ppc_recomp_shared.h');
  function generated() {
    fs.mkdirSync(path.dirname(tables), {recursive:true});
    fs.mkdirSync(path.dirname(shared), {recursive:true});
    fs.writeFileSync(cfg, 'file_path = "old/path/default.xex"\n');
    fs.writeFileSync(tables, '');
    fs.writeFileSync(shared, '// synthetic fixture');
  }
  return {p:{src,tree,data,game:kGames[game]},gen,cfg,tables,shared,bin,generated};
}
for (const game of ['bf1943','bfbc1']) {
  test(game + ' clean install generates configuration and recompiles once', async t => {
    const f = fixture(t, game);
    const calls = [];
    await prepareRecompile(f.p, game, {python:'python'}, () => {}, async (cmd,args) => {
      calls.push({cmd,args});
      assert.equal(cmd,'python');
      assert.equal(args[args.indexOf('--title')+1], game);
      assert.equal(args[args.indexOf('--gen')+1], f.gen);
      assert.equal(args[args.indexOf('--xex')+1], path.join(f.p.data,'default.xex'));
      for (const [flag,name] of [['--analyse','XenonAnalyse.exe'],['--recomp','XenonRecomp.exe'],['--xex-dump','xex_dump.exe']])
        assert.equal(args[args.indexOf(flag)+1],path.join(f.bin,name));
      f.generated();
    });
    assert.equal(calls.length, 1);
    assert.ok(fs.existsSync(f.cfg));
  });
  test(game + ' existing config reuses tables and rewrites local path', async t => {
    const f = fixture(t,game); f.generated();
    let count=0;
    await prepareRecompile(f.p,game,{python:'python'},()=>{},async(cmd,args,opts)=>{
      count++;
      assert.equal(cmd,path.join(f.bin,'XenonRecomp.exe'));
      assert.equal(opts.cwd,f.gen);
      assert.equal(args[0], kGames[game].config.replace('.toml','.local.toml'));
      assert.ok(fs.readFileSync(path.join(f.gen,args[0]),'utf8').includes(path.join(f.p.data,'default.xex').replace(/\\/g,'/')));
    });
    assert.equal(count,1);
  });
  test(game + ' missing tables regenerates configuration', async t => {
    const f=fixture(t,game); f.generated(); fs.rmSync(f.tables);
    await prepareRecompile(f.p,game,{python:'python'},()=>{},async(cmd)=>{assert.equal(cmd,'python'); f.generated();});
    assert.ok(fs.existsSync(f.tables));
  });
}
test('failed or incomplete generation cannot leave a reusable config', async t => {
  const f=fixture(t,'bfbc1');
  await assert.rejects(prepareRecompile(f.p,'bfbc1',{python:'python'},()=>{},async()=>{
    f.generated(); throw Error('generator failed');
  }), /generator failed/);
  assert.equal(fs.existsSync(f.cfg),false);
  await assert.rejects(prepareRecompile(f.p,'bfbc1',{python:'python'},()=>{},async()=>{
    f.generated(); fs.rmSync(f.shared);
  }), /not generated completely/);
  assert.equal(fs.existsSync(f.cfg),false);
});
test('missing packaged tool produces a useful error before spawning', async t => {
  const f=fixture(t,'bfbc1'); fs.rmSync(path.join(f.bin,'xex_dump.exe'));
  await assert.rejects(prepareRecompile(f.p,'bfbc1',{python:'python'},()=>{},async()=>assert.fail('spawned')), /Configuration tools are missing/);
});
