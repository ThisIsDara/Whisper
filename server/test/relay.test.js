// Network-free integration tests. A fake fetchImpl stands in for Kick's
// servers; the registry uses a throwaway ':memory:' database.
import test from 'node:test';
import assert from 'node:assert/strict';

import { buildServer, TOKEN_ENDPOINT, USERS_ENDPOINT } from '../src/index.js';
import { openDatabase } from '../src/db.js';

const ALLOWED = 'http://127.0.0.1:8931/';
const CLIENT_ID = 'server-client';
const CLIENT_SECRET = 'server-secret';

function makeDb() {
  return openDatabase(':memory:');
}

// A fetch double that records every call and delegates to `handler`.
function makeFetch(handler) {
  const calls = [];
  const fn = async (url, opts) => {
    calls.push({ url, opts });
    return handler(url, opts, calls.length);
  };
  fn.calls = calls;
  return fn;
}

function jsonResponse(status, obj) {
  const text = typeof obj === 'string' ? obj : JSON.stringify(obj);
  return {
    status,
    headers: {
      get: (name) =>
        String(name).toLowerCase() === 'content-type' ? 'application/json' : null,
    },
    text: async () => text,
  };
}

async function buildWith({ db, fetchImpl }) {
  return buildServer({ db, fetchImpl, clientId: CLIENT_ID, clientSecret: CLIENT_SECRET });
}

function userRow(db, userId) {
  return db.db
    .prepare('SELECT * FROM users WHERE kick_user_id = ?')
    .get(String(userId));
}

test('authorize rejects a non-allowlisted redirect and missing PKCE fields', async () => {
  const db = makeDb();
  const app = await buildWith({ db, fetchImpl: makeFetch(() => jsonResponse(500, {})) });

  let res = await app.inject({
    method: 'GET',
    url: `/oauth/authorize?redirect_uri=${encodeURIComponent('http://evil.example/')}&state=s&code_challenge=c&code_challenge_method=S256`,
  });
  assert.equal(res.statusCode, 400);
  assert.deepEqual(res.json(), { error: 'invalid_request' });

  // Missing state.
  res = await app.inject({
    method: 'GET',
    url: `/oauth/authorize?redirect_uri=${encodeURIComponent(ALLOWED)}&code_challenge=c&code_challenge_method=S256`,
  });
  assert.equal(res.statusCode, 400);

  // Missing code_challenge.
  res = await app.inject({
    method: 'GET',
    url: `/oauth/authorize?redirect_uri=${encodeURIComponent(ALLOWED)}&state=s&code_challenge_method=S256`,
  });
  assert.equal(res.statusCode, 400);

  // Wrong method.
  res = await app.inject({
    method: 'GET',
    url: `/oauth/authorize?redirect_uri=${encodeURIComponent(ALLOWED)}&state=s&code_challenge=c&code_challenge_method=plain`,
  });
  assert.equal(res.statusCode, 400);

  await app.close();
  db.close();
});

test('authorize 302 Location carries client_id and passthrough, sacrificial redirect first', async () => {
  const db = makeDb();
  const app = await buildWith({ db, fetchImpl: makeFetch(() => jsonResponse(500, {})) });

  const res = await app.inject({
    method: 'GET',
    url:
      `/oauth/authorize?redirect_uri=${encodeURIComponent(ALLOWED)}` +
      `&state=st123&code_challenge=ch456&code_challenge_method=S256&scope=${encodeURIComponent('user:read')}`,
  });
  assert.equal(res.statusCode, 302);

  const loc = res.headers.location;
  assert.match(loc, /client_id=server-client/);
  const sacrificial = loc.indexOf('redirect=127.0.0.1');
  assert.ok(sacrificial >= 0, 'sacrificial redirect present');
  assert.ok(sacrificial < loc.indexOf('redirect_uri='), 'redirect precedes redirect_uri');
  assert.match(loc, /state=st123/);
  assert.match(loc, /code_challenge=ch456/);
  assert.match(loc, /code_challenge_method=S256/);
  assert.match(loc, /scope=user%3Aread/);
  assert.ok(!loc.includes('client_secret'));

  await app.close();
  db.close();
});

test('token route uses server credentials and ignores attacker-supplied ones', async () => {
  const db = makeDb();
  const fetchImpl = makeFetch((url) => {
    if (url === TOKEN_ENDPOINT) {
      return jsonResponse(200, {
        access_token: 'at',
        refresh_token: 'rt',
        token_type: 'bearer',
        expires_in: 3600,
      });
    }
    if (url === USERS_ENDPOINT) {
      return jsonResponse(200, {
        data: [{ user_id: 42, name: 'Alice', profile_picture: 'http://img' }],
      });
    }
    return jsonResponse(404, {});
  });
  const app = await buildWith({ db, fetchImpl });

  const res = await app.inject({
    method: 'POST',
    url: '/oauth/token',
    payload: {
      code: 'the-code',
      redirect_uri: ALLOWED,
      code_verifier: 'verifier-xyz',
      client_id: 'attacker',
      client_secret: 'attacker-secret',
    },
  });
  assert.equal(res.statusCode, 200);

  const tokenCall = fetchImpl.calls.find((c) => c.url === TOKEN_ENDPOINT);
  const upstreamBody = tokenCall.opts.body;
  assert.match(upstreamBody, /client_id=server-client/);
  assert.match(upstreamBody, /client_secret=server-secret/);
  assert.match(upstreamBody, /code=the-code/);
  assert.match(upstreamBody, /code_verifier=verifier-xyz/);
  assert.ok(!upstreamBody.includes('attacker'), 'attacker fields never forwarded');

  await app.close();
  db.close();
});

test('token route forwards an upstream error status and body verbatim', async () => {
  const db = makeDb();
  const fetchImpl = makeFetch(() =>
    jsonResponse(400, { error: 'invalid_grant', error_description: 'bad code' }),
  );
  const app = await buildWith({ db, fetchImpl });

  const res = await app.inject({
    method: 'POST',
    url: '/oauth/token',
    payload: { code: 'c', redirect_uri: ALLOWED, code_verifier: 'v' },
  });
  assert.equal(res.statusCode, 400);
  assert.deepEqual(res.json(), { error: 'invalid_grant', error_description: 'bad code' });

  await app.close();
  db.close();
});

test('refresh forwards a credential-bearing form, returns Kick JSON unchanged, writes nothing', async () => {
  const db = makeDb();
  const upstreamJson = {
    access_token: 'new-at',
    refresh_token: 'new-rt',
    token_type: 'bearer',
    expires_in: 3600,
  };
  const fetchImpl = makeFetch((url) => {
    if (url === TOKEN_ENDPOINT) return jsonResponse(200, upstreamJson);
    return jsonResponse(404, {});
  });
  const app = await buildWith({ db, fetchImpl });

  const res = await app.inject({
    method: 'POST',
    url: '/oauth/refresh',
    payload: { refresh_token: 'old-rt' },
  });
  assert.equal(res.statusCode, 200);
  assert.deepEqual(res.json(), upstreamJson);

  const body = fetchImpl.calls[0].opts.body;
  assert.match(body, /grant_type=refresh_token/);
  assert.match(body, /refresh_token=old-rt/);
  assert.match(body, /client_id=server-client/);
  assert.match(body, /client_secret=server-secret/);

  // No registry write happens on refresh.
  const count = db.db.prepare('SELECT COUNT(*) AS n FROM users').get().n;
  assert.equal(count, 0);

  await app.close();
  db.close();
});

test('registry upsert creates one row, preserves first_seen, refreshes profile', async () => {
  const db = makeDb();
  let userVersion = 0;
  const fetchImpl = makeFetch((url) => {
    if (url === TOKEN_ENDPOINT) return jsonResponse(200, { access_token: 'at', refresh_token: 'rt' });
    if (url === USERS_ENDPOINT) {
      userVersion += 1;
      return userVersion === 1
        ? jsonResponse(200, { data: [{ user_id: 7, name: 'First', profile_picture: 'http://a' }] })
        : jsonResponse(200, { data: [{ user_id: 7, name: 'Second', profile_picture: 'http://b' }] });
    }
    return jsonResponse(404, {});
  });
  const app = await buildWith({ db, fetchImpl });

  const payload = { code: 'c', redirect_uri: ALLOWED, code_verifier: 'v' };
  await app.inject({ method: 'POST', url: '/oauth/token', payload });
  const first = userRow(db, 7);
  assert.equal(first.name, 'First');
  assert.equal(first.avatar_url, 'http://a');

  await app.inject({ method: 'POST', url: '/oauth/token', payload });
  const second = userRow(db, 7);
  assert.equal(second.name, 'Second');
  assert.equal(second.avatar_url, 'http://b');
  assert.equal(second.first_seen, first.first_seen, 'first_seen preserved');
  assert.ok(second.last_login >= first.last_login, 'last_login advances');

  const count = db.db.prepare('SELECT COUNT(*) AS n FROM users').get().n;
  assert.equal(count, 1);

  await app.close();
  db.close();
});

test('users table has exactly the five non-token columns', async () => {
  const db = makeDb();
  const columns = db.db
    .prepare('PRAGMA table_info(users)')
    .all()
    .map((c) => c.name)
    .sort();
  assert.deepEqual(columns, [
    'avatar_url',
    'first_seen',
    'kick_user_id',
    'last_login',
    'name',
  ]);
  db.close();
});

test('healthz responds ok', async () => {
  const db = makeDb();
  const app = await buildWith({ db, fetchImpl: makeFetch(() => jsonResponse(500, {})) });
  const res = await app.inject({ method: 'GET', url: '/healthz' });
  assert.equal(res.statusCode, 200);
  assert.deepEqual(res.json(), { ok: true });
  await app.close();
  db.close();
});
