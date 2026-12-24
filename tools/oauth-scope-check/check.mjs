// Is Cobalt's OAuth scope list enough for what Cobalt does, and no check vacuous?
//
// Runs Bluesky's reference PDS and a PLC directory on this machine, makes a
// throwaway account there, signs in as a public client through PAR, consent and
// the token exchange, then tries each call Cobalt makes. The AppView, chat and
// moderation services are one local stub: only the PDS's decision to let a call
// through is under test. Nothing leaves the machine and no real account is used.
//
//   npm ci && npm run check      (Node 24 or later)

import { createHash, randomBytes, webcrypto } from 'node:crypto';
import { readFileSync } from 'node:fs';
import http from 'node:http';
import { TestPds, TestPlc } from '@atproto/dev-env';
import { oauthClientMetadataSchema } from '@atproto/oauth-types';

const source = readFileSync(new URL('../../src/atproto/oauth_scope.c', import.meta.url), 'utf8');

/* The C string literal, with its two audience macros, as the compiler joins it. */
function scopeFromSource(c) {
  /* Comments go, but not the slash-star inside "blob:image/...". */
  const code = c.replace(/("[^"\n]*")|\/\*[\s\S]*?\*\//g, (_, literal) => literal ?? '');
  const literals = (s) => [...s.matchAll(/"([^"]*)"/g)].map((m) => m[1]).join('');
  const macros = Object.fromEntries(
    [...code.matchAll(/^#define (\w+) (".*")$/gm)].map((m) => [m[1], m[2]]),
  );
  let body = code.split('static const char SCOPE[] =')[1];
  body = body.slice(0, body.search(/";\s*\n/) + 1);
  return literals(body.replace(/\b[A-Z_]{3,}\b(?=\s*($|"))/gm, (n) => macros[n] ?? n));
}

const APPVIEW = 'did:web:api.bsky.app';
const CHAT = 'did:web:api.bsky.chat';
const MOD = 'did:web:mod.test';
const REDIRECT = 'http://127.0.0.1/callback';

/* ---- the stub behind the PDS ---- */
const reached = [];
const stub = http.createServer((req, res) => {
  const url = new URL(req.url, 'http://stub');
  reached.push(url.pathname);
  req.resume();
  req.on('end', () => {
    let body = {};
    /* The PDS reads the generator record to learn who serves a custom feed. */
    if (url.pathname.endsWith('com.atproto.repo.getRecord')) {
      body = {
        uri: 'at://did:plc:feedfeedfeedfeedfeedfeed/app.bsky.feed.generator/x',
        cid: 'bafyreidfayvfuwqa7qlnopdjiqrxzs6blmoeu4rujcjtnci5beludirz2a',
        value: { $type: 'app.bsky.feed.generator', did: 'did:web:feed.test', displayName: 'x', createdAt: now() },
      };
    }
    res.writeHead(200, { 'content-type': 'application/json' }).end(JSON.stringify(body));
  });
});
const now = () => new Date().toISOString();

/* ---- OAuth, by hand ---- */
const b64 = (v) => Buffer.from(v).toString('base64url');

async function dpopKey() {
  const pair = await webcrypto.subtle.generateKey({ name: 'ECDSA', namedCurve: 'P-256' }, true, ['sign']);
  const { kty, crv, x, y } = await webcrypto.subtle.exportKey('jwk', pair.publicKey);
  let nonce;
  return {
    async fetch(url, { method = 'GET', headers = {}, body, token } = {}) {
      for (let attempt = 0; ; attempt++) {
        const u = new URL(url);
        const claims = { jti: b64(randomBytes(16)), htm: method, htu: u.origin + u.pathname, iat: Math.floor(Date.now() / 1000), nonce };
        if (token) claims.ath = b64(createHash('sha256').update(token).digest());
        const head = { typ: 'dpop+jwt', alg: 'ES256', jwk: { kty, crv, x, y } };
        const input = `${b64(JSON.stringify(head))}.${b64(JSON.stringify(claims))}`;
        const sig = await webcrypto.subtle.sign({ name: 'ECDSA', hash: 'SHA-256' }, pair.privateKey, Buffer.from(input));
        const res = await fetch(url, {
          method,
          body,
          headers: { ...headers, dpop: `${input}.${b64(sig)}`, ...(token ? { authorization: `DPoP ${token}` } : {}) },
        });
        const text = await res.text();
        const next = res.headers.get('dpop-nonce');
        const stale = next && next !== nonce && /use_dpop_nonce/.test(text + res.headers.get('www-authenticate'));
        nonce = next ?? nonce;
        if (stale && attempt === 0) continue;
        let json;
        try { json = JSON.parse(text); } catch { json = { raw: text }; }
        return { status: res.status, json };
      }
    },
  };
}

/* The consent pages' own requests, which need headers fetch() will not send. */
function browser(origin) {
  const jar = new Map();
  return {
    jar,
    request(path, { method = 'GET', headers = {}, body } = {}) {
      return new Promise((resolve, reject) => {
        const cookie = [...jar].map(([k, v]) => `${k}=${v}`).join('; ');
        const req = http.request(origin + path, { method, headers: { ...headers, ...(cookie ? { cookie } : {}) } }, (res) => {
          let text = '';
          res.on('data', (d) => (text += d));
          res.on('end', () => {
            for (const c of res.headers['set-cookie'] ?? []) {
              const [pair] = c.split(';');
              const i = pair.indexOf('=');
              jar.set(pair.slice(0, i), pair.slice(i + 1));
            }
            resolve({ status: res.statusCode, headers: res.headers, text });
          });
        });
        req.on('error', reject);
        req.end(body);
      });
    },
  };
}

async function signIn(pds, account, scope) {
  const key = await dpopKey();
  const clientId = `http://localhost?${new URLSearchParams({ redirect_uri: REDIRECT, scope })}`;
  const verifier = b64(randomBytes(32));
  const form = (o) => ({
    method: 'POST',
    headers: { 'content-type': 'application/x-www-form-urlencoded' },
    body: new URLSearchParams(o).toString(),
  });

  const par = await key.fetch(`${pds}/oauth/par`, form({
    client_id: clientId, response_type: 'code', redirect_uri: REDIRECT, scope, state: b64(randomBytes(16)),
    code_challenge: b64(createHash('sha256').update(verifier).digest()), code_challenge_method: 'S256',
    login_hint: account.handle,
  }));
  if (!par.json.request_uri) throw new Error(`PAR refused: ${JSON.stringify(par.json)}`);

  const b = browser(pds);
  const page = `/oauth/authorize?${new URLSearchParams({ client_id: clientId, request_uri: par.json.request_uri })}`;
  const opened = await b.request(page, {
    headers: { 'sec-fetch-site': 'none', 'sec-fetch-mode': 'navigate', 'sec-fetch-dest': 'document' },
  });
  if (opened.status !== 200) throw new Error(`authorise page: ${opened.status}`);

  const api = async (endpoint, body) => {
    const res = await b.request(`/@atproto/oauth-provider/~api${endpoint}`, {
      method: 'POST',
      body: JSON.stringify(body),
      headers: {
        'content-type': 'application/json', origin: pds, referer: pds + page,
        'sec-fetch-site': 'same-origin', 'sec-fetch-mode': 'same-origin',
        'x-csrf-token': b.jar.get('csrf-token'),
      },
    });
    if (res.status !== 200) throw new Error(`${endpoint}: ${res.status} ${res.text}`);
    return JSON.parse(res.text);
  };
  await api('/sign-in', { locale: 'en', identifier: account.handle, password: account.password, remember: true });
  const consent = await api('/consent', { did: account.did });
  const redirect = new URL(consent.url);
  const inner = redirect.searchParams.get('redirect_uri') ? redirect.searchParams : new URLSearchParams(redirect.hash.slice(1));
  const code = inner.get('code') ?? new URLSearchParams(redirect.hash.slice(1)).get('code');
  if (!code) throw new Error(`no code in ${consent.url}`);

  const tokens = await key.fetch(`${pds}/oauth/token`, form({
    grant_type: 'authorization_code', client_id: clientId, redirect_uri: REDIRECT, code, code_verifier: verifier,
  }));
  if (!tokens.json.access_token) throw new Error(`token refused: ${JSON.stringify(tokens.json)}`);
  return { key, token: tokens.json.access_token, granted: tokens.json.scope };
}

/* ---- what Cobalt calls ---- */
function calls(did) {
  const strong = { uri: `at://${did}/app.bsky.feed.post/3kaaaaaaaaaa2`, cid: 'bafyreidfayvfuwqa7qlnopdjiqrxzs6blmoeu4rujcjtnci5beludirz2a' };
  const createdAt = now();
  const records = {
    'app.bsky.actor.profile': { displayName: 'x' },
    'app.bsky.feed.like': { subject: strong, createdAt },
    'app.bsky.feed.post': { text: 'x', createdAt },
    'app.bsky.feed.repost': { subject: strong, createdAt },
    'app.bsky.feed.threadgate': { post: strong.uri, createdAt },
    'app.bsky.graph.block': { subject: 'did:plc:aaaaaaaaaaaaaaaaaaaaaaaa', createdAt },
    'app.bsky.graph.follow': { subject: 'did:plc:aaaaaaaaaaaaaaaaaaaaaaaa', createdAt },
    'app.bsky.graph.list': { name: 'x', purpose: 'app.bsky.graph.defs#curatelist', createdAt },
    'app.bsky.graph.listitem': { subject: 'did:plc:aaaaaaaaaaaaaaaaaaaaaaaa', list: `at://${did}/app.bsky.graph.list/3kaaaaaaaaaa2`, createdAt },
  };
  const json = (nsid, body, extra = {}) => ({
    method: 'POST', nsid, headers: { 'content-type': 'application/json' }, body: JSON.stringify(body), ...extra,
  });
  const out = [];

  for (const [collection, record] of Object.entries(records)) {
    const rkey = collection === 'app.bsky.actor.profile' ? 'self' : '3kaaaaaaaaaa2';
    const value = { $type: collection, ...record };
    out.push({ label: `create ${collection}`, ...json('com.atproto.repo.createRecord', { repo: did, collection, rkey, record: value }) });
    if (['app.bsky.actor.profile', 'app.bsky.feed.threadgate', 'app.bsky.graph.list'].includes(collection)) {
      out.push({ label: `put ${collection}`, ...json('com.atproto.repo.putRecord', { repo: did, collection, rkey, record: value }) });
    }
    if (collection !== 'app.bsky.actor.profile') {
      out.push({ label: `delete ${collection}`, ...json('com.atproto.repo.deleteRecord', { repo: did, collection, rkey }) });
    }
  }

  const blob = (label, type) => ({ label, method: 'POST', nsid: 'com.atproto.repo.uploadBlob', headers: { 'content-type': type }, body: randomBytes(64) });
  out.push(blob('upload image/jpeg', 'image/jpeg'), blob('upload image/png', 'image/png'));

  const feed = 'at://did:plc:feedfeedfeedfeedfeedfeed/app.bsky.feed.generator/x';
  const list = `at://${did}/app.bsky.graph.list/3kaaaaaaaaaa2`;
  const query = {
    'app.bsky.actor.getPreferences': {},
    'app.bsky.actor.getProfile': { actor: did },
    'app.bsky.actor.searchActors': { q: 'x' },
    'app.bsky.bookmark.getBookmarks': {},
    'app.bsky.feed.getActorLikes': { actor: did },
    'app.bsky.feed.getAuthorFeed': { actor: did },
    'app.bsky.feed.getFeed': { feed },
    'app.bsky.feed.getFeedGenerator': { feed },
    'app.bsky.feed.getFeedGenerators': { feeds: feed },
    'app.bsky.feed.getLikes': { uri: strong.uri },
    'app.bsky.feed.getPostThread': { uri: strong.uri },
    'app.bsky.feed.getPosts': { uris: strong.uri },
    'app.bsky.feed.getRepostedBy': { uri: strong.uri },
    'app.bsky.feed.getTimeline': {},
    'app.bsky.feed.searchPosts': { q: 'x' },
    'app.bsky.graph.getBlocks': {},
    'app.bsky.graph.getFollowers': { actor: did },
    'app.bsky.graph.getFollows': { actor: did },
    'app.bsky.graph.getList': { list },
    'app.bsky.graph.getLists': { actor: did },
    'app.bsky.graph.getMutes': {},
    'app.bsky.graph.getStarterPack': { starterPack: `at://${did}/app.bsky.graph.starterpack/x` },
    'app.bsky.labeler.getServices': { dids: did },
    'app.bsky.notification.listNotifications': {},
    'app.bsky.unspecced.getSuggestedFeeds': {},
  };
  for (const [nsid, params] of Object.entries(query)) out.push({ label: nsid, method: 'GET', nsid, params });

  const procedure = {
    'app.bsky.actor.putPreferences': { preferences: [{ $type: 'app.bsky.actor.defs#adultContentPref', enabled: false }] },
    'app.bsky.bookmark.createBookmark': strong,
    'app.bsky.bookmark.deleteBookmark': { uri: strong.uri },
    'app.bsky.graph.muteActor': { actor: did },
    'app.bsky.graph.muteThread': { root: strong.uri },
    'app.bsky.graph.unmuteActor': { actor: did },
    'app.bsky.graph.unmuteThread': { root: strong.uri },
    'app.bsky.notification.updateSeen': { seenAt: createdAt },
  };
  for (const [nsid, body] of Object.entries(procedure)) out.push({ label: nsid, ...json(nsid, body) });

  /* Wolfram sends chat with this header (chat_typed.c). */
  const proxy = { 'atproto-proxy': `${CHAT}#bsky_chat` };
  const chatQuery = {
    'chat.bsky.convo.getConvo': { convoId: 'x' },
    'chat.bsky.convo.getConvoForMembers': { members: did },
    'chat.bsky.convo.getConvoMembers': { convoId: 'x' },
    'chat.bsky.convo.getMessages': { convoId: 'x' },
    'chat.bsky.convo.listConvoRequests': {},
    'chat.bsky.convo.listConvos': {},
    'chat.bsky.group.listJoinRequests': { convoId: 'x' },
  };
  for (const [nsid, params] of Object.entries(chatQuery)) out.push({ label: nsid, method: 'GET', nsid, params, headers: proxy });
  for (const name of [
    'convo.acceptConvo', 'convo.leaveConvo', 'convo.sendMessage', 'group.addMembers', 'group.approveJoinRequest',
    'group.createGroup', 'group.createJoinLink', 'group.disableJoinLink', 'group.editGroup', 'group.enableJoinLink',
    'group.rejectJoinRequest', 'group.removeMembers',
  ]) {
    const nsid = `chat.bsky.${name}`;
    out.push({ label: nsid, ...json(nsid, { convoId: 'x' }), headers: { 'content-type': 'application/json', ...proxy } });
  }

  out.push({ label: 'report an account', ...json('com.atproto.moderation.createReport', {
    reasonType: 'com.atproto.moderation.defs#reasonSpam', subject: { $type: 'com.atproto.admin.defs#repoRef', did },
  }) });
  return out;
}

/* Calls Cobalt makes that need no permission: they must pass with `atproto` alone. */
function unscoped(did) {
  return [
    { label: 'com.atproto.identity.resolveHandle', method: 'GET', nsid: 'com.atproto.identity.resolveHandle', params: { handle: 'scope-check.test' } },
    { label: 'com.atproto.repo.getRecord', method: 'GET', nsid: 'com.atproto.repo.getRecord', params: { repo: did, collection: 'app.bsky.actor.profile', rkey: 'self' } },
    { label: 'com.atproto.server.describeServer', method: 'GET', nsid: 'com.atproto.server.describeServer' },
  ];
}

/* Listed permissions that answer to no call Cobalt makes itself. */
const WANTED_BY_THE_PDS = new Set(['app.bsky.feed.getFeedSkeleton']);

/* Every method and collection in the list has a call above, so nothing is listed untried. */
function untried(scope, made) {
  const tried = new Set(WANTED_BY_THE_PDS);
  for (const call of made) {
    tried.add(call.nsid);
    if (/Record$/.test(call.nsid) && call.body) tried.add(JSON.parse(call.body).collection);
  }
  return [...scope.matchAll(/(?:lxm=|repo:|rpc:)([\w.]+)/g)].map((m) => m[1]).filter((n) => !tried.has(n));
}

/* The document to be hosted (docs/oauth-client-metadata.json), as the PDS would judge it. */
function checkClientMetadata(pds, scope) {
  const file = readFileSync(new URL('../../docs/oauth-client-metadata.json', import.meta.url), 'utf8');
  const doc = JSON.parse(file);
  const manager = pds.ctx.oauthProvider.clientManager;
  /* Where it is to be served: a server refuses a document naming anywhere else. */
  const hosted = 'https://croft.click/oauth/cobalt/client-metadata.json';
  if (doc.client_id !== hosted) fail(`client metadata: its client_id is not ${hosted}`);
  const judge = (d) => {
    try {
      manager.validateClientMetadata(hosted, oauthClientMetadataSchema.parse(d));
      return null;
    } catch (err) {
      return err.message;
    }
  };
  if (doc.scope !== scope) fail('client metadata: its scope is not the one in oauth_scope.c');
  const why = judge(doc);
  if (why) fail(`client metadata refused: ${why}`);
  /* So that a pass means the validator ran: a native client may not redirect elsewhere. */
  if (!judge({ ...doc, redirect_uris: ['https://elsewhere.example/callback'] })) {
    fail('client metadata: a redirect to another origin was accepted');
  }
  return 4;
}

/* Calls Cobalt's scope must not reach. */
function outside(did) {
  const json = (nsid, body) => ({ method: 'POST', nsid, headers: { 'content-type': 'application/json' }, body: JSON.stringify(body) });
  return [
    { label: 'unlisted method', method: 'GET', nsid: 'app.bsky.graph.getKnownFollowers', params: { actor: did } },
    { label: 'unlisted collection', ...json('com.atproto.repo.createRecord', {
      repo: did, collection: 'app.bsky.graph.listblock', record: { $type: 'app.bsky.graph.listblock', subject: `at://${did}/app.bsky.graph.list/x`, createdAt: now() } }) },
    { label: 'non-image blob', method: 'POST', nsid: 'com.atproto.repo.uploadBlob', headers: { 'content-type': 'video/mp4' }, body: randomBytes(64) },
  ];
}

const refused = (r) => r.json?.error === 'ScopeMissingError' || /Missing required scope/.test(r.json?.message ?? '');

async function run(pds, session, call) {
  const url = new URL(`${pds}/xrpc/${call.nsid}`);
  for (const [k, v] of Object.entries(call.params ?? {})) url.searchParams.append(k, v);
  return session.key.fetch(url.href, { method: call.method, headers: call.headers, body: call.body, token: session.token });
}

/* ---- */
await new Promise((r) => stub.listen(0, '127.0.0.1', r));
const stubUrl = `http://127.0.0.1:${stub.address().port}`;
const plc = await TestPlc.create({});
const server = await TestPds.create({
  didPlcUrl: plc.url,
  bskyAppViewUrl: stubUrl, bskyAppViewDid: APPVIEW,
  bskyChatUrl: stubUrl, bskyChatDid: CHAT,
  modServiceUrl: stubUrl, modServiceDid: MOD,
});

let failures = 0;
const fail = (text) => { failures++; console.log(`FAIL ${text}`); };
try {
  const account = { handle: 'scope-check.test', password: b64(randomBytes(18)) };
  const made = await server.getAgent().createAccount({ ...account, email: 'scope-check@example.test' });
  account.did = made.data.did;

  const scope = scopeFromSource(source);
  const full = await signIn(server.url, account, scope);
  const bare = await signIn(server.url, account, 'atproto');

  const asked = new Set(scope.split(' '));
  const granted = new Set((full.granted ?? '').split(' '));
  for (const s of asked) if (!granted.has(s)) fail(`not granted: ${s}`);

  let checks = checkClientMetadata(server.server, scope);
  for (const call of calls(account.did)) {
    checks += 2;
    const without = await run(server.url, bare, call);
    if (!refused(without)) fail(`${call.label}: allowed with no scope (${without.status} ${JSON.stringify(without.json).slice(0, 160)}), so it proves nothing`);
    const before = reached.length;
    const withAll = await run(server.url, full, call);
    if (refused(withAll)) fail(`${call.label}: ${withAll.json.message}`);
    else if (withAll.status === 401 || withAll.status === 403) fail(`${call.label}: ${withAll.status} ${JSON.stringify(withAll.json)}`);
    else if (withAll.status >= 400 && reached.length === before) {
      /* Let through by the scope check, then failed short of the stub. A report
       * does: the PDS will not send one to a loopback address. */
      console.log(`note ${call.label}: ${withAll.status} ${withAll.json.error}: ${withAll.json.message}`);
    }
  }
  for (const call of unscoped(account.did)) {
    checks++;
    const r = await run(server.url, bare, call);
    /* getRecord reads the profile the calls above wrote. */
    if (r.status !== 200) fail(`${call.label}: ${r.status} ${JSON.stringify(r.json).slice(0, 160)}`);
  }
  checks++;
  const missing = untried(scope, calls(account.did));
  if (missing.length) fail(`listed but never tried: ${missing.join(' ')}`);
  for (const call of outside(account.did)) {
    checks++;
    const r = await run(server.url, full, call);
    if (!refused(r)) fail(`${call.label}: not refused (${r.status} ${JSON.stringify(r.json).slice(0, 160)})`);
  }
  checks += asked.size;
  console.log(`oauth scope check: ${checks} checks, ${failures} failures`);
} finally {
  await server.close();
  await plc.close();
  stub.close();
}
process.exit(failures ? 1 : 0);
