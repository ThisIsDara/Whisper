// Pure helpers over the three fixed Kick OAuth endpoints.
//
// Every Kick host URL the relay ever talks to lives here and nowhere else. No
// function in this module logs, and none returns the client secret to a caller
// for forwarding — the secret is only ever placed into a form that is handed
// straight to the token POST.

export const AUTHORIZE_ENDPOINT = 'https://id.kick.com/oauth/authorize';
export const TOKEN_ENDPOINT = 'https://id.kick.com/oauth/token';
export const USERS_ENDPOINT = 'https://api.kick.com/public/v1/users';

// Kick's authorize page runs through a NextJS front end that rewrites the first
// `127.0.0.1` it sees in the query string. A sacrificial `redirect` parameter is
// emitted *before* `redirect_uri` so the substitution lands there instead of on
// the real loopback redirect. This mirrors the desktop client's direct builder.
const SACRIFICIAL_REDIRECT = '127.0.0.1';

/**
 * Build the Kick authorize URL the relay redirects the browser to.
 * Order matters: redirect, redirect_uri, client_id, then passthrough params.
 * @param {object} p
 * @param {string} p.clientId
 * @param {string} p.redirectUri
 * @param {string} p.state
 * @param {string} p.codeChallenge
 * @param {string} p.codeChallengeMethod
 * @param {string} [p.scope]
 * @returns {string}
 */
export function buildAuthorizeLocation({
  clientId,
  redirectUri,
  state,
  codeChallenge,
  codeChallengeMethod,
  scope,
}) {
  if (codeChallengeMethod !== 'S256') {
    throw new Error('unsupported code_challenge_method');
  }
  const params = new URLSearchParams();
  params.set('redirect', SACRIFICIAL_REDIRECT);
  params.set('redirect_uri', redirectUri);
  params.set('client_id', clientId);
  params.set('response_type', 'code');
  if (scope !== undefined && scope !== null && scope !== '') {
    params.set('scope', scope);
  }
  params.set('state', state);
  params.set('code_challenge', codeChallenge);
  params.set('code_challenge_method', codeChallengeMethod);
  return `${AUTHORIZE_ENDPOINT}?${params.toString()}`;
}

/**
 * URL-encoded authorization_code grant body. The server's client id/secret are
 * always the ones used here — the caller never supplies them.
 */
export function buildTokenForm({ code, redirectUri, codeVerifier, clientId, clientSecret }) {
  const form = new URLSearchParams();
  form.set('grant_type', 'authorization_code');
  form.set('code', code);
  form.set('redirect_uri', redirectUri);
  form.set('code_verifier', codeVerifier);
  form.set('client_id', clientId);
  form.set('client_secret', clientSecret);
  return form;
}

/**
 * URL-encoded refresh_token grant body.
 */
export function buildRefreshForm({ refreshToken, clientId, clientSecret }) {
  const form = new URLSearchParams();
  form.set('grant_type', 'refresh_token');
  form.set('refresh_token', refreshToken);
  form.set('client_id', clientId);
  form.set('client_secret', clientSecret);
  return form;
}

/**
 * Parse JSON without throwing. Returns the decoded value or null.
 */
export function parseJsonSafely(text) {
  try {
    return JSON.parse(text);
  } catch {
    return null;
  }
}
