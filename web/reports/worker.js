// Bug reports from the game: POST /api/report takes one, the rest is a page for the owner (secret ADMIN_KEY).
// The body is "RRB1", the text's length (u32, little endian), JSON text, then an optional picture (JPEG, PNG before 1.0.6).
const MAX_BODY = 2_300_000, MAX_TEXT = 700_000, MAX_PNG = 1_900_000, PER_HOUR = 15;
// D1's free plan holds 500 MB. Above DB_TEXT_ONLY a report comes without its picture and no capture is taken (pictures are three
// quarters of the space); above DB_FULL nothing is (503: the game keeps the report and tries again later).
const DB_TEXT_ONLY = 350e6, DB_FULL = 450e6;
const dbSize = async env => (await env.DB.prepare('SELECT 1').run()).meta.size_after || 0;
const isJpeg = b => b[0] === 0xff && b[1] === 0xd8 && b[2] === 0xff; // from 1.0.6 on; a PNG before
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

// A GS capture for a Visual report (the game's drawing of two frames, LZMA), sent after its report in parts:
// "RRC1", 16-letter token (the report's "capture"), part, parts (u16 each), then the bytes. Kept one row per part.
const MAX_PART = 1_900_000, MAX_PARTS = 12;
async function takeCapture(request, env) {
  if (Number(request.headers.get('content-length') || 0) > MAX_PART + 64) return plain('too large', 413);
  if (await tooMany(env, request, 'capture', 60)) return plain('slow down', 429);
  const body = new Uint8Array(await request.arrayBuffer());
  if (body.length < 25 || body.length > MAX_PART + 64 || dec.decode(body.subarray(0, 4)) !== 'RRC1') return plain('bad', 400);
  const token = dec.decode(body.subarray(4, 20)), v = new DataView(body.buffer), part = v.getUint16(20, true), parts = v.getUint16(22, true);
  if (!/^[0-9a-f]{16}$/.test(token) || !parts || parts > MAX_PARTS || part >= parts) return plain('bad', 400);
  if (await dbSize(env) >= DB_TEXT_ONLY) return plain('no room', 413); // the game drops the capture
  const r = await env.DB.prepare("SELECT id FROM reports WHERE json_extract(data, '$.capture') = ? ORDER BY id DESC LIMIT 1").bind(token).first();
  if (!r) return plain('no report', 404);
  await env.DB.prepare('INSERT OR REPLACE INTO captures (id, part, parts, bytes) VALUES (?, ?, ?, ?)').bind(r.id, part, parts, body.slice(24).buffer).run();
  return plain('ok');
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
  const isPicture = png.length > 8 && png.length <= MAX_PNG && (isJpeg(png) || png[0] === 0x89 && png[1] === 0x50 && png[2] === 0x4e && png[3] === 0x47);
  // Automatic reports that mostly repeat: three of a kind from one phone model and version are enough. 'ok', so the game drops it.
  const repeats = d.auto && ['Otomatis: low memory', 'Otomatis: gambar'].find(k => String(d.text).startsWith(k));
  if (repeats) {
    const { n: same } = await env.DB.prepare('SELECT COUNT(*) n FROM reports WHERE phone = ? AND version = ? AND substr(text, 1, ?) = ?').bind(cut(d.phone, 80), cut(d.version, 20), repeats.length, repeats).first();
    if (same >= 3) return plain('ok');
  }
  const size = await dbSize(env);
  if (size >= DB_FULL) return plain('full', 503);
  const r = await env.DB.prepare('INSERT INTO reports (created, version, phone, android, text, track, data) VALUES (?, ?, ?, ?, ?, ?, ?)')
    .bind(now(), cut(d.version, 20), cut(d.phone, 80), cut(d.android, 30), cut(d.text, 500), cut(d.track, 60), text).run();
  if (isPicture && size < DB_TEXT_ONLY) await env.DB.prepare('INSERT INTO shots VALUES (?, ?)').bind(r.meta.last_row_id, png.slice().buffer).run();
  return plain('ok');
}

const style = `:root{color-scheme:dark}*{box-sizing:border-box}body{margin:0;background:#0d0f18;color:#e8eaf2;font:15px/1.5 system-ui,sans-serif}
main{max-width:1000px;margin:auto;padding:20px}h1{font-size:22px;margin:0}a{color:#ffd83b;text-decoration:none}header{display:flex;justify-content:space-between;align-items:center;gap:12px;flex-wrap:wrap;margin-bottom:18px}
.card{display:flex;gap:14px;background:#171a27;border:1px solid #282d40;border-radius:10px;padding:12px;margin-bottom:10px;color:inherit}.card img{width:170px;border-radius:6px;background:#000;align-self:flex-start}.card.done{opacity:.5}
.muted{color:#98a0b8;font-size:13px}pre{background:#080a11;border:1px solid #282d40;border-radius:8px;padding:12px;overflow:auto;max-height:460px;font-size:12px;white-space:pre-wrap;overflow-wrap:anywhere}
button,input{font:inherit;padding:8px 14px;border-radius:8px;border:1px solid #3a4160;background:#20253a;color:inherit}button{cursor:pointer}.main{background:#ffd83b;color:#111;border:0}form{display:inline}
.shot{width:100%;border-radius:8px}table{border-collapse:collapse;margin:14px 0}td{padding:3px 16px 3px 0;vertical-align:top}svg{width:100%;height:90px;background:#080a11;border-radius:8px}nav{display:flex;gap:6px;flex-wrap:wrap;align-items:center}nav a{padding:6px 12px;border-radius:8px;background:#171a27;border:1px solid #282d40;color:#e8eaf2}nav a.on{background:#ffd83b;color:#111;border-color:#ffd83b}
.wide{overflow-x:auto}table.grid{width:100%;font-size:13px}.grid th{text-align:left;color:#98a0b8;font-weight:600;padding:6px 10px 6px 0;border-bottom:1px solid #282d40;white-space:nowrap}.grid td{padding:6px 10px 6px 0;border-bottom:1px solid #1c2030}
.good{color:#7ee08a}.warn{color:#ffd83b}.bad{color:#ff7a7a;font-weight:600}.tag{display:inline-block;font-size:11px;padding:1px 7px;border-radius:9px;background:#262b40;margin:1px 0}
section{margin:18px 0}h2{font-size:17px;margin:0 0 6px}.line{display:block;padding:6px 10px;border-radius:8px;background:#171a27;margin-bottom:4px;color:inherit}.line.done{opacity:.5}
.chip{display:inline-block;font-size:12px;font-weight:600;padding:1px 8px;border-radius:10px;background:#ffd83b;color:#111;vertical-align:middle}
.kinds{display:flex;flex-wrap:wrap;gap:6px}.kinds a{padding:3px 10px;border-radius:14px;background:#171a27;border:1px solid #282d40;color:inherit}.kinds a.on{background:#ffd83b;color:#111}
@media(max-width:600px){.card{flex-direction:column}.card img{width:100%}}`;
const page = (title, body) => new Response(`<!doctype html><html lang="id"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><meta name="robots" content="noindex"><title>${title}</title><style>${style}</style><main>${body}</main></html>`,
  { headers: { 'content-type': 'text/html; charset=utf-8', 'cache-control': 'no-store', 'content-security-policy': "default-src 'none'; style-src 'unsafe-inline'; img-src 'self'; form-action 'self'; frame-ancestors 'none'; base-uri 'none'", 'referrer-policy': 'same-origin', 'x-content-type-options': 'nosniff' } });
const date = s => new Date(s * 1000).toLocaleString('id-ID', { timeZone: 'Asia/Jakarta', dateStyle: 'medium', timeStyle: 'short' });

function fpsChart(samples) {
  const a = (Array.isArray(samples) ? samples : []).filter(s => Array.isArray(s)).map(s => Number(s[1]) || 0);
  if (a.length < 2) return '';
  const pts = a.map((v, i) => `${(i / (a.length - 1) * 600).toFixed(1)},${(85 - Math.min(v, 65) / 65 * 80).toFixed(1)}`).join(' ');
  return `<h3>FPS, ${a.length} detik terakhir (terendah ${Math.min(...a)})</h3><svg viewBox="0 0 600 90" preserveAspectRatio="none"><polyline points="${pts}" fill="none" stroke="#ffd83b" stroke-width="2" vector-effect="non-scaling-stroke"/></svg>`;
}

// The other tabs read a few fields out of each report's JSON in the database (the log stays there).
// The kind the player picked in the bug form (game 0.5 and up; sent in English as "label"), shown in Indonesian as in the game.
const LABELS = [['Performance', 'Performa'], ['Visual', 'Visual'], ['Gameplay', 'Gameplay'], ['Touch controls', 'Kontrol sentuh'], ['Gamepad', 'Gamepad'], ['Sound', 'Suara'],
  ['Crash', 'Crash'], ['Freeze', 'Macet'], ['Menus', 'Menu'], ['Saves', 'Save'], ['Language / text', 'Bahasa / teks'], ['Other', 'Lainnya']];
const labelName = l => (LABELS.find(x => x[0] === l) || [l, l])[1];
const chip = l => l ? `<span class="chip">${esc(labelName(l))}</span> ` : '';
const FIELDS = `r.id, r.created, r.version, r.phone, r.android, r.text, r.track, r.done, json_extract(data, '$.auto') auto, json_extract(data, '$.label') label,
  json_extract(data, '$.chip') chip, json_extract(data, '$.gpu') gpu, json_extract(data, '$.screen') screen, json_extract(data, '$.cores') cores,
  json_extract(data, '$.memoryMB') ram, json_extract(data, '$.samples') samples, substr(json_extract(data, '$.ends'), 1, 4000) ends,
  substr(json_extract(data, '$.settings'), 1, 6000) settings`;
const ISSUES = [
  ['crash', 'Crash / tertutup sendiri', r => (r.auto == 1 && !/low memory/i.test(r.text || '')) || /crash|force close|keluar sendiri|tertutup|ketutup|mental/i.test(r.text || '')],
  ['memory', 'RAM habis (Android menutup game)', r => /LOW_MEMORY/.test(r.ends || '') || /low memory|memori|ram/i.test(r.text || '')],
  ['perf', 'Performa (lag, fps, panas)', r => /lag|patah|fps|lemot|berat|stutter|drop|panas|lambat|leg\b|nge-?lag/i.test(r.text || '')],
  ['gfx', 'Grafis / tampilan', r => /grafi|glitch|tekstur|hitam|layar|widescreen|kedip|blank|warna|hilang|transparan|bayang|glow|asap|gambar|tampil|menu|item|jebakan|buff|power/i.test(r.text || '')],
  ['control', 'Kontrol (tombol, stunt, gyro, gamepad)', r => /tombol|kontrol|stunt|gyro|gamepad|stik|sentuh|touch|freestyle|salto|setir|analog/i.test(r.text || '')],
  ['sound', 'Suara', r => /suara|audio|musik|bunyi|sound/i.test(r.text || '')],
  ['data', 'Pasang data / simpan', r => /save|simpan|pasang|install|rrpk|\biso\b|\bbin\b|data/i.test(r.text || '')],
];
const issuesOf = r => { if (r.label) return ['label:' + r.label]; const k = ISSUES.filter(([, , t]) => t(r)).map(([k]) => k); return k.length ? k : [String(r.text || '').trim() ? 'other' : 'blank']; };
const issueName = k => k.startsWith('label:') ? 'Jenis: ' + labelName(k.slice(6)) : (ISSUES.find(i => i[0] === k) || [k, k === 'blank' ? 'Tanpa deskripsi' : 'Lainnya'])[1];
function cfg(text) { // "[graphics.cfg]\nkey=value..." -> {key: value} of graphics.cfg
  const o = {}; let part = '';
  for (const line of String(text || '').split('\n')) {
    const h = line.match(/^\[(.+)\]$/); if (h) { part = h[1]; continue; }
    const m = line.match(/^([a-z_0-9]+)=(.*)$/); if (m && part === 'graphics.cfg') o[m[1]] = m[2].trim();
  }
  return o;
}
function perf(samples) { // samples: [seconds, fps, worst frame ms, heat C, game RAM MB, 0 menu / 1 race / 2 paused]
  let a = []; try { a = JSON.parse(samples || '[]'); } catch { }
  a = (Array.isArray(a) ? a : []).filter(s => Array.isArray(s) && s.length >= 6);
  const race = a.filter(s => s[5] == 1), use = race.length ? race : a;
  if (!use.length) return null;
  const fps = use.map(s => Number(s[1]) || 0).sort((x, y) => x - y);
  return { n: use.length, racing: race.length > 0, avg: Math.round(fps.reduce((x, y) => x + y, 0) / fps.length), low: fps[Math.floor(fps.length * 0.05)], min: fps[0],
    worst: Math.max(...use.map(s => Number(s[2]) || 0)), heat: Math.max(...a.map(s => Number(s[3]) || 0)), mem: Math.max(...a.map(s => Number(s[4]) || 0)) };
}
const gpuName = g => String(g || '').split(' / ')[0].trim();
const setting = c => ['resolution', 'detail', 'fps', 'hd_textures', 'glow', 'dust'].filter(k => k in c).map(k => `${k.replace('hd_textures', 'hd').replace('resolution', 'res')}=${c[k]}`).join(' ');
const fpsCell = v => v == null ? '<td class="muted">-</td>' : `<td class="${v < 30 ? 'bad' : v < 50 ? 'warn' : 'good'}">${v}</td>`;
async function rows(env) {
  const { results } = await env.DB.prepare(`SELECT ${FIELDS} FROM reports r ORDER BY r.id DESC LIMIT 300`).all();
  return results.map(r => ({ ...r, perf: perf(r.samples), cfg: cfg(r.settings), issues: issuesOf(r) }));
}
const nav = at => `<nav>${[['/', 'Laporan'], ['/devices', 'Perangkat'], ['/perf', 'Performa'], ['/issues', 'Isu']].map(([h, t]) => `<a class="${at === h ? 'on' : ''}" href="${h}">${t}</a>`).join('')}<form method="post" action="/logout"><button>Keluar</button></form></nav>`;
const csv = (name, head, data) => new Response([head, ...data].map(r => r.map(v => { const s = String(v ?? ''); return /[",\n;]/.test(s) ? `"${s.replace(/"/g, '""')}"` : s; }).join(',')).join('\n'),
  { headers: { 'content-type': 'text/csv; charset=utf-8', 'content-disposition': `attachment; filename="${name}"`, 'cache-control': 'no-store' } });

function deviceList(all) {
  const by = new Map();
  for (const r of all) {
    const k = `${r.phone}|${r.chip}`;
    if (!by.has(k)) by.set(k, { phone: r.phone, chip: r.chip, gpu: gpuName(r.gpu), ram: r.ram, screen: r.screen, android: r.android, cores: r.cores, version: r.version, last: r.created, cfg: r.cfg, ids: [], perf: [], issues: new Set() });
    const d = by.get(k); for (const [f, v] of [['gpu', gpuName(r.gpu)], ['ram', r.ram], ['screen', r.screen], ['cores', r.cores]]) if (!d[f] && v) d[f] = v;
    if (!Object.keys(d.cfg).length) d.cfg = r.cfg;
    d.ids.push(r.id); if (r.perf) d.perf.push(r.perf); r.issues.forEach(i => d.issues.add(i));
  }
  return [...by.values()].map(d => {
    const p = d.perf.filter(x => x.racing).length ? d.perf.filter(x => x.racing) : d.perf;
    return { ...d, avg: p.length ? Math.round(p.reduce((x, y) => x + y.avg, 0) / p.length) : null, min: p.length ? Math.min(...p.map(x => x.min)) : null,
      heat: p.length ? Math.max(...d.perf.map(x => x.heat)) || null : null, mem: p.length ? Math.max(...d.perf.map(x => x.mem)) : null };
  }).sort((a, b) => b.last - a.last);
}
async function devices(env, url) {
  const list = deviceList(await rows(env));
  if (url.pathname.endsWith('.csv')) return csv('perangkat.csv', ['hp', 'chip', 'gpu', 'ram_mb', 'layar', 'android', 'inti', 'versi_terakhir', 'laporan', 'fps_rata', 'fps_terendah', 'suhu_maks', 'ram_game_maks_mb', 'setelan', 'isu', 'id_laporan'],
    list.map(d => [d.phone, d.chip, d.gpu, d.ram, d.screen, d.android, d.cores, d.version, d.ids.length, d.avg, d.min, d.heat, d.mem, setting(d.cfg), [...d.issues].map(issueName).join('; '), d.ids.join(' ')]));
  const body = list.map(d => `<tr><td><b>${esc(d.phone)}</b><div class="muted">${esc(d.chip)}</div></td><td>${esc(d.gpu)}</td><td>${d.ram ? esc(d.ram) + ' MB' : '-'}</td><td>${esc(d.screen)}</td><td>${esc(d.android)}</td>
<td>${d.ids.map(i => `<a href="/r/${i}">#${i}</a>`).join(' ')}</td>${fpsCell(d.avg)}${fpsCell(d.min)}<td>${d.heat || '-'}</td><td>${d.mem ?? '-'}</td><td class="muted">${esc(setting(d.cfg))}</td><td>${[...d.issues].map(i => `<span class="tag">${esc(issueName(i))}</span>`).join(' ')}</td></tr>`).join('');
  return page('Perangkat', `<header><h1>Perangkat (${list.length})</h1>${nav('/devices')}</header><p class="muted">Satu baris per HP. FPS dari detik-detik balapan di laporan (rata-rata dan terendah). Suhu dalam °C, RAM game dalam MB. <a href="/devices.csv">Unduh CSV</a></p>
<div class="wide"><table class="grid"><tr><th>HP / chip</th><th>GPU</th><th>RAM</th><th>Layar</th><th>Android</th><th>Laporan</th><th>FPS rata</th><th>FPS min</th><th>Suhu</th><th>RAM game</th><th>Setelan</th><th>Isu</th></tr>${body}</table></div>`);
}
async function perfPage(env, url) {
  const all = await rows(env);
  if (url.pathname.endsWith('.csv')) return csv('laporan.csv', ['id', 'waktu', 'versi', 'hp', 'chip', 'gpu', 'ram_mb', 'layar', 'android', 'trek', 'otomatis', 'selesai', 'detik_sampel', 'saat_balapan', 'fps_rata', 'fps_5persen', 'fps_min', 'frame_terburuk_ms', 'suhu_maks', 'ram_game_maks_mb', 'setelan', 'isu', 'teks'],
    all.map(r => [r.id, new Date(r.created * 1000).toISOString(), r.version, r.phone, r.chip, gpuName(r.gpu), r.ram, r.screen, r.android, r.track, r.auto ? 1 : 0, r.done, r.perf?.n, r.perf?.racing ? 1 : 0, r.perf?.avg, r.perf?.low, r.perf?.min, r.perf?.worst, r.perf?.heat, r.perf?.mem, setting(r.cfg), r.issues.map(issueName).join('; '), r.text]));
  const body = all.map(r => { const p = r.perf || {}; return `<tr><td><a href="/r/${r.id}">#${r.id}</a></td><td>${esc(r.phone)}<div class="muted">${esc(gpuName(r.gpu))}</div></td><td>v${esc(r.version)}</td><td class="muted">${esc(setting(r.cfg))}</td>
<td>${p.n ?? '-'}${p.n && !p.racing ? ' <span class="muted">(menu)</span>' : ''}</td>${fpsCell(p.avg)}${fpsCell(p.low)}${fpsCell(p.min)}<td>${p.worst ?? '-'}</td><td>${p.heat || '-'}</td><td>${p.mem ?? '-'}</td><td>${esc(r.track)}</td></tr>`; }).join('');
  return page('Performa', `<header><h1>Performa</h1>${nav('/perf')}</header><p class="muted">Satu baris per laporan, dari sampel per detik (maks 120 detik terakhir). FPS 5% = 5% detik terburuk. Pemakaian CPU/GPU belum dikirim game. <a href="/reports.csv">Unduh CSV semua laporan</a></p>
<div class="wide"><table class="grid"><tr><th>#</th><th>HP / GPU</th><th>Versi</th><th>Setelan</th><th>Detik</th><th>FPS rata</th><th>FPS 5%</th><th>FPS min</th><th>Frame terburuk (ms)</th><th>Suhu</th><th>RAM game</th><th>Trek</th></tr>${body}</table></div>`);
}
async function issues(env) {
  const all = await rows(env), keys = [...LABELS.map(l => 'label:' + l[0]), ...ISSUES.map(i => i[0]), 'other', 'blank'];
  const parts = keys.map(k => {
    const list = all.filter(r => r.issues.includes(k)); if (!list.length) return '';
    const open = list.filter(r => !r.done).length;
    return `<section><h2>${esc(issueName(k))} <span class="muted">${list.length} laporan, ${open} belum selesai, ${new Set(list.map(r => r.phone)).size} HP</span></h2>
${list.map(r => `<a class="line${r.done ? ' done' : ''}" href="/r/${r.id}"><b>#${r.id}</b> ${chip(r.label)}${esc(cut(r.text || 'Tanpa deskripsi', 140))} <span class="muted">${esc(r.phone)} · v${esc(r.version)}</span></a>`).join('')}</section>`;
  }).join('');
  return page('Isu', `<header><h1>Isu</h1>${nav('/issues')}</header><p class="muted">Laporan dengan jenis (game 0.5 ke atas) masuk ke jenis yang dipilih pemain. Laporan lama dikelompokkan otomatis dari kata di deskripsi, laporan crash otomatis, dan alasan Android menutup game. Satu laporan bisa masuk beberapa kelompok.</p>${parts || '<p class="muted">Belum ada laporan.</p>'}`);
}

async function list(env, url) {
  const all = url.searchParams.has('all'), want = url.searchParams.get('label') || '';
  const { results: found } = await env.DB.prepare(`SELECT r.id, created, version, phone, android, text, track, done, json_extract(data, '$.label') label, s.id shot FROM reports r LEFT JOIN shots s ON s.id = r.id ${all ? '' : 'WHERE done = 0'} ORDER BY r.id DESC LIMIT 200`).all();
  const results = want ? found.filter(r => r.label === want) : found;
  const link = l => { const q = new URLSearchParams(); if (all) q.set('all', ''); if (l) q.set('label', l); const t = q.toString().replace('all=', 'all'); return '/' + (t ? '?' + t : ''); };
  const kinds = `<p class="kinds"><a class="${want ? '' : 'on'}" href="${link('')}">Semua jenis (${found.length})</a>${LABELS.map(([l, n]) => [l, n, found.filter(r => r.label === l).length]).filter(x => x[2]).map(([l, n, c]) => `<a class="${want === l ? 'on' : ''}" href="${link(l)}">${esc(n)} (${c})</a>`).join('')}</p>`;
  const cards = results.map(r => `<a class="card${r.done ? ' done' : ''}" href="/r/${r.id}">${r.shot ? `<img loading="lazy" src="/shot/${r.id}" alt="">` : ''}<div><b>#${r.id} ${chip(r.label)}${esc(r.text || 'Tanpa deskripsi')}</b><div class="muted">${esc(r.phone)} · Android ${esc(r.android)} · v${esc(r.version)}${r.track ? ' · ' + esc(r.track) : ''}</div><div class="muted">${date(r.created)}</div></div></a>`).join('');
  return page('Laporan bug', `<header><h1>Laporan bug</h1>${nav('/')}</header><p><a href="${all ? '/' : '/?all'}">${all ? 'Yang belum selesai saja' : 'Tampilkan semua (termasuk selesai)'}</a></p>${kinds}${cards || '<p class="muted">Belum ada laporan.</p>'}`);
}
async function one(env, id) {
  const r = await env.DB.prepare('SELECT r.*, s.id shot FROM reports r LEFT JOIN shots s ON s.id = r.id WHERE r.id = ?').bind(id).first();
  if (!r) return plain('not found', 404);
  const d = JSON.parse(r.data), block = (name, v) => v ? `<h3>${name}</h3><pre>${esc(v)}</pre>` : '';
  const rows = [['Waktu', date(r.created)], ['Jenis', d.label ? labelName(d.label) : '-'], ['Versi', d.version], ['HP', d.phone], ['Android', d.android], ['Chip', d.chip], ['GPU', d.gpu], ['Layar', d.screen], ['Inti / RAM', `${d.cores} / ${d.memoryMB} MB`], ['Trek', d.track], ['Menu / fase', `${d.menu} / ${d.phase}`], ['Jam balapan', d.raceClock], ['Lama main', `${d.upSeconds} detik`]];
  return page(`Laporan #${id}`, `<header><a href="/">&larr; Semua laporan</a><div><form method="post" action="/done/${id}"><button class="main">${r.done ? 'Buka lagi' : 'Tandai selesai'}</button></form> <form method="post" action="/delete/${id}"><button>Hapus</button></form></div></header>
<h1>#${id} ${esc(d.text || 'Tanpa deskripsi')}</h1>${d.capture ? `<p><a href="/capture/${id}">Unduh rekaman GS</a> <span class="muted">(tools/gscap.py, lalu PS2_GS_REPLAY)</span></p>` : ''}${r.shot ? `<p><a href="/shot/${id}"><img class="shot" src="/shot/${id}" alt="Layar saat dilaporkan"></a></p>` : ''}
<table>${rows.map(([a, b]) => `<tr><td class="muted">${a}</td><td>${esc(b)}</td></tr>`).join('')}</table>${fpsChart(d.samples)}${block('Crash', d.crash)}${block('Cara game terakhir berhenti', d.ends)}${block('Pengaturan', d.settings)}${block('Log', d.log)}`);
}

export default {
  async fetch(request, env) {
    if (!env.ADMIN_KEY) return plain('ADMIN_KEY is not set', 500);
    const url = new URL(request.url), path = url.pathname, posting = request.method === 'POST';
    if (path === '/api/report') return posting ? take(request, env) : plain('POST only', 405);
    if (path === '/api/capture') return posting ? takeCapture(request, env) : plain('POST only', 405);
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
    const [, what, id] = path.match(/^\/(r|shot|capture|done|delete)\/(\d+)$/) || [];
    if (what === 'capture' && !posting) { // the parts joined: tools/gscap.py makes the file for PS2_GS_REPLAY
      const { results } = await env.DB.prepare('SELECT part, parts, bytes FROM captures WHERE id = ? ORDER BY part').bind(id).all();
      if (!results.length || results.length !== results[0].parts) return plain(results.length ? 'parts missing' : 'not found', 404);
      const all = new Uint8Array(results.reduce((n, p) => n + p.bytes.byteLength, 0)); let at = 0;
      for (const p of results) { all.set(new Uint8Array(p.bytes), at); at += p.bytes.byteLength; }
      return new Response(all, { headers: { 'content-type': 'application/octet-stream', 'content-disposition': `attachment; filename="report-${id}.rrcap"`, 'cache-control': 'private, no-store' } });
    }
    if (what === 'r' && !posting) return one(env, Number(id));
    if (what === 'shot' && !posting) {
      const s = await env.DB.prepare('SELECT png FROM shots WHERE id = ?').bind(id).first();
      return s ? new Response(new Uint8Array(s.png), { headers: { 'content-type': isJpeg(new Uint8Array(s.png)) ? 'image/jpeg' : 'image/png', 'x-content-type-options': 'nosniff', 'cache-control': 'private, max-age=86400' } }) : plain('not found', 404);
    }
    if (what === 'done' && posting) { await env.DB.prepare('UPDATE reports SET done = 1 - done WHERE id = ?').bind(id).run(); return go('/'); }
    if (what === 'delete' && posting) { await env.DB.batch([env.DB.prepare('DELETE FROM shots WHERE id = ?').bind(id), env.DB.prepare('DELETE FROM captures WHERE id = ?').bind(id), env.DB.prepare('DELETE FROM reports WHERE id = ?').bind(id)]); return go('/'); }
    if (path === '/devices' || path === '/devices.csv') return devices(env, url);
    if (path === '/perf' || path === '/reports.csv') return perfPage(env, url);
    if (path === '/issues') return issues(env);
    return path === '/' ? list(env, url) : plain('not found', 404);
  }
};
