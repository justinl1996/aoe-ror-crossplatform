// Players for tools/relay_client_test.py: each is its own instance of the
// WebAssembly module, connected to a real relay.
//   node run.mjs MODULE RELAY_URL RELAY_PID OTHER_RELAY_URL
import { strict as assert } from 'node:assert';
import { pathToFileURL } from 'node:url';

const [modulePath, relayUrl, relayPid, otherUrl] = process.argv.slice(2);
const load = (await import(pathToFileURL(modulePath))).default;
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

const ERR = (code) => (0x88770000 + code) | 0;
const NOCONNECTION = ERR(170), NONEWPLAYERS = ERR(330), INVALIDPLAYER = ERR(150), SENDTOOBIG = ERR(230);

async function until(what, check) {
  for (let i = 0; i < 300; ++i) {
    if (check()) return;
    await sleep(10);
  }
  assert.fail('timed out: ' + what);
}

async function player({ data = 'units', relays = [{ label: 'Internet', url: relayUrl }], pick = 0 } = {}) {
  const errors = [];
  const m = await load({
    relays,
    printErr: (line) => errors.push(line),
    preRun: [(mod) => { mod.FS.mkdir('/data2'); mod.FS.writeFile('/data2/empires.dat', data); }],
  });
  const text = (name) => m.cwrap(name, 'string', []);
  const p = {
    errors,
    providers: text('t_providers'), start: m.cwrap('t_start', 'string', ['number']), sessions: text('t_sessions'), players: text('t_players'),
    desc: text('t_session_desc'), receive: text('t_receive'),
    nameOf: m.cwrap('t_name_of', 'string', ['number']),
    create: m.cwrap('t_create', 'number', ['string', 'string', 'number']),
    join: m.cwrap('t_join', 'number', ['number', 'string']),
    sendRaw: m.cwrap('t_send', 'number', ['number', 'string', 'number']),
    optionsRaw: m.cwrap('t_set_data', 'number', ['string', 'number']),
    rename: m.cwrap('t_set_name', 'number', ['string']),
    enableNew: m.cwrap('t_enable_new', 'number', ['number']),
    destroy: m.cwrap('t_destroy', 'number', []), close: m.cwrap('t_close', 'number', []),
    release: m.cwrap('t_release', null, []),
    get id() { return m._t_self(); },
  };
  p.send = (to, s) => p.sendRaw(to, s, s.length);
  p.options = (s) => p.optionsRaw(s, s.length);
  p.expect = async (want) => {
    let got = '';
    await until(want, () => (got = p.receive()) !== '');
    assert.equal(got, want);
  };
  p.pick = (i) => assert.equal(p.start(i), relays.map((r) => r.label).join(';'));
  if (pick !== null) p.pick(pick);
  return p;
}

async function room(title, count, max = 8) {
  const all = [];
  for (let i = 0; i < count; ++i) all.push(await player());
  const [host, ...others] = all;
  await until('host connected', () => host.create(title, 'P0', max) === 0);
  for (const [i, p] of others.entries()) {
    let index = -1;
    await until(title + ' listed', () =>
      (index = p.sessions().split(';').findIndex((s) => s.startsWith(title + ' ' + (i + 1)))) >= 0);
    assert.equal(p.join(index, 'P' + (i + 1)), 0);
    for (const earlier of all.slice(0, i + 1)) await earlier.expect(`created ${p.id} P${i + 1}/info`);
  }
  return all;
}

const tests = {
  async 'nothing blocks before the connection is up'() {
    const p = await player();
    assert.equal(p.sessions(), '');
    assert.equal(p.create('Early', 'Ann', 8), NOCONNECTION);
  },

  async 'players, names and packets'() {
    const [a, b, c] = await room('Packets', 3);
    const everyone = `${a.id}=P0/info;${b.id}=P1/info;${c.id}=P2/info;`;
    for (const p of [a, b, c]) {
      await until('roster', () => p.players() === everyone);
      assert.equal(p.desc(), 'Packets 3/8');
      assert.equal(p.nameOf(b.id), 'P1');
      assert.equal(p.nameOf(12345), 'invalid');
    }
    assert.equal(a.send(0, 'all'), 0);
    await b.expect(`data ${a.id}>0 all`);
    await c.expect(`data ${a.id}>0 all`);
    assert.equal(b.send(a.id, 'one'), 0);
    await a.expect(`data ${b.id}>${a.id} one`);
    assert.equal(c.sendRaw(0, 'x'.repeat(3999), 3999), 0);
    await a.expect(`data ${c.id}>0 large 3999`);
    await b.expect(`data ${c.id}>0 large 3999`);
    assert.equal(c.sendRaw(0, 'x'.repeat(4000), 4000), SENDTOOBIG);
    assert.equal(c.send(12345, 'nobody'), INVALIDPLAYER);
    for (const p of [a, b, c]) assert.equal(p.receive(), '');
  },

  async 'host options and renames'() {
    const [a, b] = await room('Options', 2);
    assert.equal(a.options('settings'), 0);
    await b.expect(`options ${a.id} settings`);
    assert.equal(b.rename('Bea'), 0);
    await a.expect(`renamed ${b.id} Bea`);
    assert.equal(a.nameOf(b.id), 'Bea');
  },

  async 'a started game takes nobody and survives its host'() {
    const [a, b, c] = await room('Started', 3);
    const late = await player();
    await until('listed', () => late.sessions().includes('Started 3/8'));
    assert.equal(a.enableNew(0), 0);
    await until('unlisted', () => !late.sessions().includes('Started'));
    assert.equal(a.destroy(), 0);
    assert.equal(a.close(), 0);
    for (const p of [b, c]) await p.expect(`destroyed ${a.id}`);
    await b.expect('host');
    assert.equal(b.nameOf(a.id), 'invalid');
    assert.equal(b.send(0, 'on we go'), 0);
    await c.expect(`data ${b.id}>0 on we go`);
  },

  async 'the host leaving the setup screen ends the session'() {
    const [a, b] = await room('Setup', 2);
    a.release();  // without Close
    await b.expect('lost');
    assert.equal(b.nameOf(b.id), 'P1');
    assert.equal(b.nameOf(a.id), 'invalid');
    assert.equal(b.close(), 0);
    await until('new session', () => b.create('Setup again', 'P1', 8) === 0);
    assert.equal(b.players(), `${b.id}=P1/info;`);
  },

  async 'a full game is not offered, and losing the race for it is reported'() {
    const host = await player(), x = await player(), y = await player();
    await until('created', () => host.create('Two', 'P0', 2) === 0);
    const find = (p) => p.sessions().split(';').findIndex((s) => s.startsWith('Two 1'));
    await until('listed', () => find(x) >= 0 && find(y) >= 0);
    // Both join before either hears of the other.
    assert.equal(x.join(find(x), 'X'), 0);
    assert.equal(y.join(find(y), 'Y'), 0);
    // Either may reach the relay first.
    let news = '';
    await until('one joined', () => (news = host.receive()) !== '');
    const loser = news === `created ${x.id} X/info` ? y : x;
    if (loser === x) assert.equal(news, `created ${y.id} Y/info`);
    await loser.expect('lost');
    assert.equal(loser.close(), 0);
    await until('unlisted', () => !loser.sessions().includes('Two'));
    assert.equal(host.receive(), '');
  },

  async 'leaving and joining again at once'() {
    const [a, b] = await room('Again', 2);
    await sleep(100);  // the list b holds is from before it joined
    b.sessions();
    const index = b.sessions().split(';').findIndex((s) => s.startsWith('Again'));
    a.send(0, 'old');
    await sleep(100);  // arrived, not read
    b.close();
    assert.equal(b.join(index, 'P1'), 0);
    await a.expect(`destroyed ${b.id}`);
    await a.expect(`created ${b.id} P1/info`);
    a.send(0, 'new');
    await b.expect(`data ${a.id}>0 new`);
  },

  async 'other game data, other games'() {
    const [a] = await room('Same data', 1);
    const other = await player({ data: 'other units' }), same = await player();
    await until('listed', () => same.sessions().includes('Same data'));
    assert.ok(!other.sessions().includes('Same data'));
    a.close();
  },

  async 'choosing between relays'() {
    const relays = [
      { label: 'One (5 ms)', url: relayUrl }, { label: 'Two (9 ms)', url: otherUrl },
      { label: 'Down (no answer)', url: 'ws://127.0.0.1:9/relay' },
    ];
    const hosts = [await player({ relays }), await player({ relays, pick: 1 })];
    for (const [i, host] of hosts.entries())
      await until('hosted', () => host.create('On ' + (i + 1), 'P0', 8) === 0);
    const p = await player({ relays, pick: null });
    p.providers();
    await sleep(500);
    // The lists are there at once, without another look.
    p.pick(1);
    assert.ok(p.sessions().includes('On 2 1/8') && !p.sessions().includes('On 1'));
    assert.equal(p.join(p.sessions().split(';').findIndex((s) => s.startsWith('On 2')), 'P1'), 0);
    await hosts[1].expect(`created ${p.id} P1/info`);
    assert.equal(p.send(0, 'hi'), 0);
    await hosts[1].expect(`data ${p.id}>0 hi`);
    // Back to the connection screen, and to the other relay.
    p.release();
    await hosts[1].expect(`destroyed ${p.id}`);
    p.pick(0);
    await until('the other list', () => p.sessions().includes('On 1 1/8'));
    assert.ok(!p.sessions().includes('On 2'));
    assert.equal(p.join(p.sessions().split(';').findIndex((s) => s.startsWith('On 1')), 'P1'), 0);
    await hosts[0].expect(`created ${p.id} P1/info`);
    p.release();
    p.pick(2);
    assert.equal(p.sessions(), '');
    assert.equal(p.create('None', 'Ann', 8), NOCONNECTION);
    for (const host of hosts) host.close();
  },

  async 'relay names in the game\'s character set'() {
    const p = await player({ relays: [{ label: 'S\u00e3o Paulo \u6771 ' + 'x'.repeat(90), url: relayUrl }], pick: null });
    const m = p.providers();  // decoded as UTF-8: the \u00e3 byte alone is invalid
    assert.ok(m.startsWith('S\ufffdo Paulo ? xxx'));
    assert.equal([...m].length, 79);
  },

  async 'no relay'() {
    const p = await player({ relays: [{ label: 'Down', url: 'ws://127.0.0.1:9/relay' }] });
    await until('refused', () => p.errors.length > 0);
    assert.equal(p.create('None', 'Ann', 8), NOCONNECTION);
  },
};

let failed = 0;
async function run(name, test) {
  try { await test(); console.log('ok    ' + name); }
  catch (e) { ++failed; console.log('FAIL  ' + name + '\n' + e.stack); }
}
await Promise.all(Object.entries(tests).map(([name, test]) => run(name, test)));

// Last, as it stops the relay.
await run('the relay going away ends the session', async () => {
  const [a, b] = await room('Cut', 2);
  process.kill(Number(relayPid), 'SIGTERM');
  for (const p of [a, b]) {
    await p.expect('lost');
    assert.equal(p.close(), 0);
    assert.equal(p.create('After', 'Ann', 8), NOCONNECTION);
  }
});
console.log(failed ? `${failed} failed` : 'all passed');
process.exit(failed ? 1 : 0);
