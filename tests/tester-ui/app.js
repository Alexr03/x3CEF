'use strict';
const say = (name, data) => fetch(`https://${GetParentResourceName()}/${name}`, {
  method: 'POST', headers: {'Content-Type': 'application/json; charset=UTF-8'}, body: JSON.stringify(data),
});
const works = promise => promise.then(r => r.ok, () => false);
const text = url => fetch(url).then(async r => `${r.status} ${await r.text()}`, e => `failed ${e}`);

async function checks(port) {
  const out = {};
  const check = (name, ok, seen) => { out[name] = ok ? 'ok' : `WRONG: ${seen}`; };
  let r, t;
  check('name', GetParentResourceName() === 'tester', GetParentResourceName());
  check('origin', location.origin === 'https://x3cef-tester', location.origin);
  r = await say('echo', {a: 'ü€"\n', b: [1, 2]}).then(r => r.json(), String);
  check('callback', r.a === 'ü€"\n' && r.b[1] === 2, JSON.stringify(r));
  const many = await Promise.all([...Array(200).keys()].map(n => say('echo', {n}).then(r => r.json())));
  check('200 callbacks at once', many.every((m, n) => m.n === n), 'mixed up');
  r = await say('late', {}).then(r => r.json(), String);
  check('late reply', r.late === true, JSON.stringify(r));
  r = await say('nobody', {}).then(r => r.status, String);
  check('callback nobody has', r === 404, r);
  for (const base of ['x3cef://tester/', 'https://x3cef-tester/', 'nui://tester/', 'https://cfx-nui-tester/', '/', 'x3cef://other/', 'https://x3cef-other/', 'nui://other/', 'https://cfx-nui-other/'])
    check(`file ${base}`, (t = await text(base + 'sub/a file.txt')).startsWith('200 found'), t);
  check("another mod's callback", !(await works(fetch('https://other/echo', {method: 'POST', body: '{}'}))), 'answered');
  for (const path of ['../outside.txt', '%2e%2e/outside.txt', '..%2foutside.txt', '..%5coutside.txt', 'sub/..%2f..%2foutside.txt', 'C:/Windows/win.ini', '/C:/Windows/win.ini', 'index.html::$DATA'])
    for (const base of ['x3cef://tester/', 'nui://tester/', 'https://x3cef-tester/'])
      check(`stays inside: ${base}${path}`, !(t = await text(base + path)).startsWith('200'), t);
  // as a page's own frame, script and picture: the scheme's name for its mod, storage and callbacks
  t = await new Promise(done => {
    const f = document.createElement('iframe');
    addEventListener('message', e => { if (e.source === f.contentWindow) { f.remove(); done(e.data); } });
    setTimeout(() => done('nothing came'), 3000);
    f.src = 'x3cef://tester/frame.html';
    document.body.append(f);
  });
  check('page at x3cef://', t === 'tester x3cef://tester picture echo kept', t);
  check('missing file', (t = await text('/none.txt')).startsWith('404'), t);
  check('route', (t = await text('/settings/sound')).includes('x3CEF test page'), t);
  r = await fetch('/sub/a file.txt', {headers: {Range: 'bytes=2-4'}});
  t = await r.text();
  check('range', r.status === 206 && t === 'und', `${r.status} ${t}`);
  check('no network: http', !(await works(fetch(`http://127.0.0.1:${port}/quiet-http`, {mode: 'no-cors'}).then(() => ({ok: true})))), 'answered');
  check('no network: https', !(await works(fetch('https://example.invalid/', {mode: 'no-cors'}).then(() => ({ok: true})))), 'answered');
  check('no network: socket', await new Promise(done => {
    try { const s = new WebSocket(`ws://127.0.0.1:${port}/quiet-socket`); s.onopen = () => done(false); s.onerror = () => done(true); } catch { done(true); }
  }), 'opened');
  check('no network: picture', await new Promise(done => { const i = new Image(); i.onload = () => done(false); i.onerror = () => done(true); i.src = `http://127.0.0.1:${port}/quiet-picture`; }), 'loaded');
  t = await new Promise(done => {
    const w = new Worker(URL.createObjectURL(new Blob([`fetch('http://127.0.0.1:${port}/quiet-worker',{mode:'no-cors'}).then(()=>postMessage('answered'),()=>postMessage('refused'))`])));
    w.onmessage = e => done(e.data); w.onerror = () => done('refused');
  });
  check('no network: worker', t === 'refused', t);
  t = await new Promise(done => {
    const w = new Worker(`/worker.js?port=${port}`);
    w.onmessage = e => done(e.data); w.onerror = () => done('refused');
  });
  check("no network: a worker file's socket", t === 'refused', t);
  const mine = window.name;
  window.name = 'x3cef:other'; // a mod that may use the network
  await new Promise(done => setTimeout(done, 300)); // the name goes to another process
  check("no network: under another mod's name", !(await works(fetch(`http://127.0.0.1:${port}/quiet-name`, {mode: 'no-cors'}).then(() => ({ok: true})))), 'answered');
  window.name = mine;
  const transport = `try { const t = new WebTransport('https://127.0.0.1:${port}/'); t.ready.catch(() => {}); t.closed.catch(() => {}); } catch {}`;
  (0, eval)(transport); // QUIC: the test's own server says whether anything came
  new Worker(URL.createObjectURL(new Blob([transport])));
  await new Promise(done => setTimeout(done, 1000));
  const inner = document.createElement('iframe'); // an empty frame has a window of its own
  document.body.append(inner);
  check('no network: calls', typeof RTCPeerConnection === 'undefined' && !inner.contentWindow.RTCPeerConnection && !inner.contentWindow.webkitRTCPeerConnection, 'there');
  inner.remove();
  try { // a call's relay server, by TCP; the test's own server says whether it was reached
    const c = new RTCPeerConnection({iceTransportPolicy: 'relay', iceServers: [{urls: `turn:127.0.0.1:${port}?transport=tcp`, username: 'u', credential: 'p'}]});
    c.createDataChannel('d');
    await c.setLocalDescription();
    await new Promise(done => setTimeout(done, 1500));
    c.close();
  } catch {}
  check('no window', window.open('nui://tester/') === null, 'opened');
  check('keeps things', (localStorage.setItem('k', 'v'), localStorage.getItem('k') === 'v'), 'lost');
  try { void parent.document.body; check('host is out of reach', false, 'reached'); } catch { check('host is out of reach', true); }
  await say('results', out);
}

addEventListener('message', e => {
  if (e.data.action === 'checks') checks(e.data.port).catch(x => say('results', {all: `WRONG: ${x}`}));
  if (e.data.action === 'state')
    say('state', {n: e.data.n, text: document.querySelector('#text').value, clicks, doubles, keys, scrolled: document.querySelector('#scroll').scrollTop, focus: document.hasFocus()});
});
let clicks = 0, doubles = 0;
const keys = [];
document.querySelector('#button').onclick = () => { ++clicks; };
document.querySelector('#button').ondblclick = () => { ++doubles; };
addEventListener('keydown', e => keys.push(e.code));
say('loaded', {first: true});
