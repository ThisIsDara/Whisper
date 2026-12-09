# Whisper auth relay

A small self-hosted OAuth relay for the Whisper desktop client. It holds the
Kick `client_id`/`client_secret` on the server so a distributed Whisper build can
sign users in without shipping any Kick credentials inside the executable.

The relay does **only** three things — authorize, token exchange, refresh. It
never proxies chat (REST or WebSocket): once signed in, the client talks to Kick
directly. It also never stores OAuth tokens.

## Why these choices

- **Fastify 5** — schema validation, a built-in `inject()` for network-free
  integration tests, and an official `@fastify/rate-limit` plugin.
- **Plain ESM JavaScript, no build step** — the image is just `node` + the app.
- **`node:sqlite` (`DatabaseSync`)** instead of `better-sqlite3` — no native
  module, so no compiler in the image and no prebuild download. The base image
  is `node:24-alpine`; the local dev toolchain runs Node 26.
- **Two runtime dependencies only** — `fastify` and `@fastify/rate-limit`, pinned
  by the committed `package-lock.json` (`lockfileVersion` 3). The Dockerfile runs
  `npm ci` against it, so builds are reproducible.

## The endpoint contract

| Method | Path               | Purpose                                                    |
| ------ | ------------------ | ---------------------------------------------------------- |
| GET    | `/healthz`         | Liveness probe → `{ "ok": true }`.                         |
| GET    | `/oauth/authorize` | Validates the loopback redirect + PKCE, 302s to Kick.      |
| POST   | `/oauth/token`     | Exchanges an auth `code` for tokens (server credentials).  |
| POST   | `/oauth/refresh`   | Refreshes an access token (server credentials).            |

Hard rules enforced by the relay:

- `redirect_uri` must equal **exactly** `http://127.0.0.1:8931/`; anything else
  is rejected with a fixed `400 {"error":"invalid_request"}` (no echo).
- `state`, `code_challenge` and `code_challenge_method=S256` are required on
  `/oauth/authorize`.
- Any `client_id` or `client_secret` in an incoming JSON body is ignored and
  **never forwarded**. Only the server's own credentials are used.
- Kick's status and raw body are forwarded verbatim on token/refresh.
- Tokens are never logged and never persisted.

## What is stored

A single SQLite table, written best-effort after a successful token exchange:

```sql
CREATE TABLE users (
  kick_user_id TEXT PRIMARY KEY,
  name         TEXT,
  avatar_url   TEXT,
  first_seen   TEXT,
  last_login   TEXT
);
```

There is **no column that can hold a token**. A repeat login refreshes
`name`/`avatar_url`/`last_login` while preserving `first_seen`. A failed registry
write never fails a successful sign-in.

## Deploy

1. **DNS** — create an `A` record for your relay host (e.g. `relay.example.com`)
   pointing at the VPS. Caddy uses it to obtain a certificate.
2. **Config** — copy the example env file and fill it in:

   ```sh
   cp .env.example .env
   ```

   Set `KICK_CLIENT_ID` and `KICK_CLIENT_SECRET` to your Kick app's values, and
   set `DOMAIN=relay.example.com`. **Never commit `.env` or the client secret.**
3. **Register the redirect** — in the Kick developer app, register the redirect
   URL `http://127.0.0.1:8931/` (the desktop client's loopback callback).
4. **Data dir** — the registry is bind-mounted at `./data`; create it and make it
   writable by the container user:

   ```sh
   mkdir -p data && sudo chown 1000:1000 data
   ```
5. **Run**:

   ```sh
   docker compose up -d
   ```

6. **Verify**:

   ```sh
   curl -fsS https://relay.example.com/healthz   # -> {"ok":true}
   ```

Caddy obtains the certificate automatically and reverse-proxies `relay:3000`.

## Point the client at the relay

Build Whisper with the relay address compiled in; no Kick credentials are needed
in the client:

```sh
cmake --preset default -DWHISPER_PROXY_URL=https://relay.example.com -DWHISPER_DISABLE_LOCAL_CREDENTIALS=ON
```

When `WHISPER_PROXY_URL` is set the client routes authorize, exchange and refresh
through the relay and sends credential-free bodies. A local build without the
variable keeps using its own `WHISPER_KICK_CLIENT_ID`/`_SECRET` directly.

## Non-goals

- Chat REST and WebSocket are **not** proxied.
- No user admin UI.
- No per-user authentication on the relay — it is a stateless, credential-holding
  shim, not an account service.

## Develop / test

```sh
npm install
npm test        # node:test + fastify.inject, fake Kick transport, :memory: db
npm start       # requires KICK_CLIENT_ID / KICK_CLIENT_SECRET
```
