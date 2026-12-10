// Whisper auth relay: a stateless, credential-holding shim in front of Kick's
// OAuth endpoints. It performs authorize, token exchange and refresh only. It
// never proxies chat (REST or WebSocket) and never stores tokens.
import { pathToFileURL } from 'node:url';
import Fastify from 'fastify';
import rateLimit from '@fastify/rate-limit';

import {
  AUTHORIZE_ENDPOINT,
  TOKEN_ENDPOINT,
  USERS_ENDPOINT,
  buildAuthorizeLocation,
  buildTokenForm,
  buildRefreshForm,
  parseJsonSafely,
} from './kick.js';
import { openDatabase } from './db.js';

// Only the desktop client's registered loopback redirect is ever honoured.
const ALLOWED_REDIRECT = 'http://127.0.0.1:8931/';
const DEFAULT_SCOPE =
  'user:read channel:read chat:write moderation:ban moderation:chat_message:manage';

// Fixed error bodies: never echo the request back to the caller.
const INVALID_REQUEST = Object.freeze({ error: 'invalid_request' });
const UPSTREAM_UNREACHABLE = Object.freeze({ error: 'upstream_unreachable' });

/**
 * Build (but do not listen on) the Fastify app.
 * @param {object} opts
 * @param {ReturnType<typeof openDatabase>} opts.db
 * @param {typeof fetch} [opts.fetchImpl]
 * @param {string} opts.clientId
 * @param {string} opts.clientSecret
 * @param {boolean|object} [opts.logger] off by default; redacted when enabled
 * @returns {Promise<import('fastify').FastifyInstance>}
 */
export async function buildServer({
  db,
  fetchImpl = globalThis.fetch,
  clientId,
  clientSecret,
  logger = false,
}) {
  const loggerOpt =
    logger === false
      ? false
      : logger === true
        ? { redact: ['req.headers.authorization', 'req.headers.cookie'] }
        : logger;

  const app = Fastify({
    bodyLimit: 16384,
    logger: loggerOpt,
  });

  await app.register(rateLimit, {
    max: 60,
    timeWindow: '1 minute',
  });

  const strictLimit = { rateLimit: { max: 10, timeWindow: '1 minute' } };

  app.get('/healthz', async () => ({ ok: true }));

  app.get('/oauth/authorize', async (req, reply) => {
    const query = req.query ?? {};
    const redirectUri = query.redirect_uri;
    const state = query.state;
    const codeChallenge = query.code_challenge;
    const codeChallengeMethod = query.code_challenge_method;
    const scope = query.scope;

    if (
      redirectUri !== ALLOWED_REDIRECT ||
      !state ||
      !codeChallenge ||
      codeChallengeMethod !== 'S256'
    ) {
      return reply.code(400).send(INVALID_REQUEST);
    }

    const location = buildAuthorizeLocation({
      clientId,
      redirectUri: ALLOWED_REDIRECT,
      state,
      codeChallenge,
      codeChallengeMethod: 'S256',
      scope,
    });
    return reply.redirect(location, 302);
  });

  app.post('/oauth/token', { config: strictLimit }, async (req, reply) => {
    const body = req.body ?? {};
    // Explicit whitelist: any client_id/client_secret in the incoming body is
    // ignored and never forwarded. Only the server's credentials are used.
    const code = body.code;
    const redirectUri = body.redirect_uri;
    const codeVerifier = body.code_verifier;

    if (redirectUri !== ALLOWED_REDIRECT || !code || !codeVerifier) {
      return reply.code(400).send(INVALID_REQUEST);
    }

    const form = buildTokenForm({
      code,
      redirectUri: ALLOWED_REDIRECT,
      codeVerifier,
      clientId,
      clientSecret,
    });

    let upstream;
    try {
      upstream = await fetchImpl(TOKEN_ENDPOINT, {
        method: 'POST',
        headers: {
          'content-type': 'application/x-www-form-urlencoded',
          accept: 'application/json',
        },
        body: form.toString(),
      });
    } catch {
      return reply.code(502).send(UPSTREAM_UNREACHABLE);
    }

    const status = upstream.status;
    const text = await upstream.text();

    if (status === 200) {
      // Best-effort registry write. A failure here must never fail a
      // successful sign-in (D-02); the tokens live only in local variables.
      try {
        const tokens = parseJsonSafely(text);
        const accessToken = tokens && tokens.access_token;
        if (accessToken) {
          const userResp = await fetchImpl(USERS_ENDPOINT, {
            headers: {
              authorization: `Bearer ${accessToken}`,
              accept: 'application/json',
            },
          });
          const userJson = parseJsonSafely(await userResp.text());
          const row =
            userJson && Array.isArray(userJson.data) ? userJson.data[0] : undefined;
          if (row && row.user_id != null && row.name) {
            db.upsertUser({
              userId: row.user_id,
              name: row.name,
              avatarUrl: row.profile_picture,
            });
          }
        }
      } catch {
        req.log.warn('relay: registry upsert skipped');
      }
    }

    return forward(reply, upstream, status, text);
  });

  app.post('/oauth/refresh', { config: strictLimit }, async (req, reply) => {
    const body = req.body ?? {};
    const refreshToken = body.refresh_token;
    if (!refreshToken) {
      return reply.code(400).send(INVALID_REQUEST);
    }

    const form = buildRefreshForm({ refreshToken, clientId, clientSecret });

    let upstream;
    try {
      upstream = await fetchImpl(TOKEN_ENDPOINT, {
        method: 'POST',
        headers: {
          'content-type': 'application/x-www-form-urlencoded',
          accept: 'application/json',
        },
        body: form.toString(),
      });
    } catch {
      return reply.code(502).send(UPSTREAM_UNREACHABLE);
    }

    const status = upstream.status;
    const text = await upstream.text();
    return forward(reply, upstream, status, text);
  });

  return app;
}

// Forward Kick's status and raw body verbatim, preserving its content type.
function forward(reply, upstream, status, text) {
  const contentType = upstream.headers?.get?.('content-type');
  if (contentType) {
    reply.header('content-type', contentType);
  }
  return reply.code(status).send(text);
}

// Only listen when executed directly, so importing buildServer in tests is
// side-effect free.
const isMain =
  process.argv[1] != null && import.meta.url === pathToFileURL(process.argv[1]).href;

if (isMain) {
  const port = Number(process.env.PORT ?? 3000);
  const dbPath = process.env.DATABASE_PATH ?? '/data/whisper.db';
  const clientId = process.env.KICK_CLIENT_ID;
  const clientSecret = process.env.KICK_CLIENT_SECRET;

  if (!clientId || !clientSecret) {
    console.error('KICK_CLIENT_ID and KICK_CLIENT_SECRET are required');
    process.exit(1);
  }

  const db = openDatabase(dbPath);
  const app = await buildServer({ db, clientId, clientSecret, logger: true });

  const shutdown = async () => {
    try {
      await app.close();
      db.close();
    } finally {
      process.exit(0);
    }
  };
  process.on('SIGINT', shutdown);
  process.on('SIGTERM', shutdown);

  await app.listen({ port, host: '0.0.0.0' });
  app.log.info(`whisper-auth-relay listening on :${port}`);
}

export { AUTHORIZE_ENDPOINT, TOKEN_ENDPOINT, USERS_ENDPOINT };
