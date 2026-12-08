// Bug reports from the game: POST /api/report takes one, the rest is a page for the owner (secret ADMIN_KEY).
// The body is "RRB1", the text's length (u32, little endian), JSON text, then an optional PNG.
const MAX_BODY = 2_300_000, MAX_TEXT = 700_000, MAX_PNG = 1_900_000, PER_HOUR = 15, MAX_REPORTS = 300;
const enc = new TextEncoder(), dec = new TextDecoder();
const now = () => Math.floor(Date.now() / 1000);
const esc = s => String(s ?? '').replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]);
const cut = (s, n) => String(s ?? '').slice(0, n);
async function hmac(key, text) {
  const k = await crypto.subtle.importKey('raw', enc.encode(key), { name: 'HMAC', hash: 'SHA-256' }, false, ['sign']);
  return [...new Uint8Array(await crypto.subtle.sign('HMAC', k, enc.encode(text)))].map(b => b.toString(16).padStart(2, '0')).join('');
}
// Compared as MACs, so the time taken tells nothing.
const same = async (key, a, b) => (await hmac(key, a)) === (await hmac(key, b));
const plain = (text, status = 200) => new Response(text, { status, headers: { 'content-type': 'text/plain' } });
const go = (to, cookie) => new Response(null, { status: 303, headers: { location: to, ...(cookie ? { 'set-cookie': cookie } : {}) } });

async function tooMany(env, request, kind, limit) {
  const who = await hmac(env.ADMIN_KEY, kind + (request.headers.get('cf-connecting-ip') || ''));
  const old = now() - 3600;
  await env.DB.prepare('DELETE FROM hits WHERE created < ?').bind(old).run();
  const { n } = await env.DB.prepare('SELECT COUNT(*) n FROM hits WHERE who = ?').bind(who).first();
  if (n >= limit) return true;
  await env.DB.prepare('INSERT INTO hits VALUES (?, ?)').bind(who, now()).run();
  return false;
}

async function take(request, env) {
  if (Number(request.headers.get('content-length') || 0) > MAX_BODY) return plain('too large', 413);
  if (await tooMany(env, request, 'report', PER_HOUR)) return plain('slow down', 429);
  const body = new Uint8Array(await request.arrayBuffer());
  if (body.length > MAX_BODY) return plain('too large', 413);
  if (body.length < 10 || dec.decode(body.subarray(0, 4)) !== 'RRB1') return plain('bad', 400);
  const n = new DataView(body.buffer).getUint32(4, true);
  if (n > MAX_TEXT || 8 + n > body.length) return plain('bad', 400);
  const text = dec.decode(body.subarray(8, 8 + n)), png = body.subarray(8 + n);
  let d;
  try { d = JSON.parse(text); } catch { return plain('bad', 400); }
  if (!d || typeof d !== 'object' || Array.isArray(d)) return plain('bad', 400);
  const isPng = png.length > 8 && png.length <= MAX_PNG && png[0] === 0x89 && png[1] === 0x50 && png[2] === 0x4e && png[3] === 0x47;
  const { n: count } = await env.DB.prepare('SELECT COUNT(*) n FROM reports').first();
  if (count >= MAX_REPORTS) return plain('full', 503);
  const r = await env.DB.prepare('INSERT INTO reports (created, version, phone, android, text, track, data) VALUES (?, ?, ?, ?, ?, ?, ?)')
    .bind(now(), cut(d.version, 20), cut(d.phone, 80), cut(d.android, 30), cut(d.text, 500), cut(d.track, 60), text).run();
  if (isPng) await env.DB.prepare('INSERT INTO shots VALUES (?, ?)').bind(r.meta.last_row_id, png.slice().buffer).run();
  return plain('ok');
}

const style = `:root{color-scheme:dark}*{box-sizing:border-box}body{margin:0;background:#0d0f18;color:#e8eaf2;font:15px/1.5 system-ui,sans-serif}
main{max-width:1000px;margin:auto;padding:20px}h1{font-size:22px;margin:0}a{color:#ffd83b;text-decoration:none}header{display:flex;justify-content:space-between;align-items:center;gap:12px;flex-wrap:wrap;margin-bottom:18px}
.card{display:flex;gap:14px;background:#171a27;border:1px solid #282d40;border-radius:10px;padding:12px;margin-bottom:10px;color:inherit}.card img{width:170px;border-radius:6px;background:#000;align-self:flex-start}.card.done{opacity:.5}
.muted{color:#98a0b8;font-size:13px}pre{background:#080a11;border:1px solid #282d40;border-radius:8px;padding:12px;overflow:auto;max-height:460px;font-size:12px;white-space:pre-wrap;overflow-wrap:anywhere}
button,input{font:inherit;padding:8px 14px;border-radius:8px;border:1px solid #3a4160;background:#20253a;color:inherit}button{cursor:pointer}.main{background:#ffd83b;color:#111;border:0}form{display:inline}
.shot{width:100%;border-radius:8px}table{border-collapse:collapse;margin:14px 0}td{padding:3px 16px 3px 0;vertical-align:top}svg{width:100%;height:90px;background:#080a11;border-radius:8px}@media(max-width:600px){.card{flex-direction:column}.card img{width:100%}}`;
const page = (title, body) => new Response(`<!doctype html><html lang="id"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><meta name="robots" content="noindex"><title>${title}</title><style>${style}</style><main>${body}</main></html>`,
  { headers: { 'content-type': 'text/html; charset=utf-8', 'cache-control': 'no-store', 'content-security-policy': "default-src 'none'; style-src 'unsafe-inline'; img-src 'self'; form-action 'self'; frame-ancestors 'none'; base-uri 'none'", 'referrer-policy': 'same-origin', 'x-content-type-options': 'nosniff' } });
const date = s => new Date(s * 1000).toLocaleString('id-ID', { timeZone: 'Asia/Jakarta', dateStyle: 'medium', timeStyle: 'short' });

function fpsChart(samples) {
  const a = (Array.isArray(samples) ? samples : []).filter(s => Array.isArray(s)).map(s => Number(s[1]) || 0);
  if (a.length < 2) return '';
  const pts = a.map((v, i) => `${(i / (a.length - 1) * 600).toFixed(1)},${(85 - Math.min(v, 65) / 65 * 80).toFixed(1)}`).join(' ');
  return `<h3>FPS, ${a.length} detik terakhir (terendah ${Math.min(...a)})</h3><svg viewBox="0 0 600 90" preserveAspectRatio="none"><polyline points="${pts}" fill="none" stroke="#ffd83b" stroke-width="2" vector-effect="non-scaling-stroke"/></svg>`;
}

async function list(env, url) {
  const all = url.searchParams.has('all');
  const { results } = await env.DB.prepare(`SELECT r.id, created, version, phone, android, text, track, done, s.id shot FROM reports r LEFT JOIN shots s ON s.id = r.id ${all ? '' : 'WHERE done = 0'} ORDER BY r.id DESC LIMIT 200`).all();
  const cards = results.map(r => `<a class="card${r.done ? ' done' : ''}" href="/r/${r.id}">${r.shot ? `<img loading="lazy" src="/shot/${r.id}" alt="">` : ''}<div><b>#${r.id} ${esc(r.text || 'Tanpa deskripsi')}</b><div class="muted">${esc(r.phone)} · Android ${esc(r.android)} · v${esc(r.version)}${r.track ? ' · ' + esc(r.track) : ''}</div><div class="muted">${date(r.created)}</div></div></a>`).join('');
  return page('Laporan bug', `<header><h1>Laporan bug</h1><div><a href="${all ? '/' : '/?all'}">${all ? 'Yang belum selesai' : 'Semua'}</a> &nbsp; <form method="post" action="/logout"><button>Keluar</button></form></div></header>${cards || '<p class="muted">Belum ada laporan.</p>'}`);
}
async function one(env, id) {
  const r = await env.DB.prepare('SELECT r.*, s.id shot FROM reports r LEFT JOIN shots s ON s.id = r.id WHERE r.id = ?').bind(id).first();
  if (!r) return plain('not found', 404);
  const d = JSON.parse(r.data), block = (name, v) => v ? `<h3>${name}</h3><pre>${esc(v)}</pre>` : '';
  const rows = [['Waktu', date(r.created)], ['Versi', d.version], ['HP', d.phone], ['Android', d.android], ['Chip', d.chip], ['GPU', d.gpu], ['Layar', d.screen], ['Inti / RAM', `${d.cores} / ${d.memoryMB} MB`], ['Trek', d.track], ['Menu / fase', `${d.menu} / ${d.phase}`], ['Jam balapan', d.raceClock], ['Lama main', `${d.upSeconds} detik`]];
  return page(`Laporan #${id}`, `<header><a href="/">&larr; Semua laporan</a><div><form method="post" action="/done/${id}"><button class="main">${r.done ? 'Buka lagi' : 'Tandai selesai'}</button></form> <form method="post" action="/delete/${id}"><button>Hapus</button></form></div></header>
<h1>#${id} ${esc(d.text || 'Tanpa deskripsi')}</h1>${r.shot ? `<p><a href="/shot/${id}"><img class="shot" src="/shot/${id}" alt="Layar saat dilaporkan"></a></p>` : ''}
<table>${rows.map(([a, b]) => `<tr><td class="muted">${a}</td><td>${esc(b)}</td></tr>`).join('')}</table>${fpsChart(d.samples)}${block('Crash', d.crash)}${block('Cara game terakhir berhenti', d.ends)}${block('Pengaturan', d.settings)}${block('Log', d.log)}`);
}

export default {
  async fetch(request, env) {
    if (!env.ADMIN_KEY) return plain('ADMIN_KEY is not set', 500);
    const url = new URL(request.url), path = url.pathname, posting = request.method === 'POST';
    if (path === '/api/report') return posting ? take(request, env) : plain('POST only', 405);
    if (posting && request.headers.get('origin') !== url.origin) return plain('bad origin', 403);
    if (path === '/login' && posting) {
      if (await tooMany(env, request, 'login', 10)) return plain('Terlalu banyak percobaan, coba lagi nanti.', 429);
      const key = String((await request.formData()).get('key') || '');
      if (!await same(env.ADMIN_KEY, key, env.ADMIN_KEY)) return go('/');
      const until = now() + 30 * 86400;
      return go('/', `s=${until}.${await hmac(env.ADMIN_KEY, 'session' + until)}; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=2592000`);
    }
    const [until, mac] = ((request.headers.get('cookie') || '').match(/(?:^|; )s=([0-9]+\.[0-9a-f]+)/)?.[1] || '').split('.');
    if (!until || Number(until) < now() || !await same(env.ADMIN_KEY, mac, await hmac(env.ADMIN_KEY, 'session' + until)))
      return page('Masuk', '<h1>Rumble Racing: laporan bug</h1><form method="post" action="/login"><p><input type="password" name="key" placeholder="Kata sandi" autocomplete="current-password" required> <button class="main">Masuk</button></p></form>');
    if (path === '/logout' && posting) return go('/', 's=; Path=/; Max-Age=0');
    const [, what, id] = path.match(/^\/(r|shot|done|delete)\/(\d+)$/) || [];
    if (what === 'r' && !posting) return one(env, Number(id));
    if (what === 'shot' && !posting) {
      const s = await env.DB.prepare('SELECT png FROM shots WHERE id = ?').bind(id).first();
      return s ? new Response(new Uint8Array(s.png), { headers: { 'content-type': 'image/png', 'x-content-type-options': 'nosniff', 'cache-control': 'private, max-age=86400' } }) : plain('not found', 404);
    }
    if (what === 'done' && posting) { await env.DB.prepare('UPDATE reports SET done = 1 - done WHERE id = ?').bind(id).run(); return go('/'); }
    if (what === 'delete' && posting) { await env.DB.batch([env.DB.prepare('DELETE FROM shots WHERE id = ?').bind(id), env.DB.prepare('DELETE FROM reports WHERE id = ?').bind(id)]); return go('/'); }
    return path === '/' ? list(env, url) : plain('not found', 404);
  }
};
