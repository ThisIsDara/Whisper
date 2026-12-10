// SQLite registry: the only persistent state the relay keeps.
//
// The table stores identity fields derived from a Kick profile and nothing
// else. Tokens are never a parameter of any function in this module and there
// is no column that could hold one.
import { DatabaseSync } from 'node:sqlite';

const SCHEMA = `
CREATE TABLE IF NOT EXISTS users (
  kick_user_id TEXT PRIMARY KEY,
  name         TEXT,
  avatar_url   TEXT,
  first_seen   TEXT,
  last_login   TEXT
)
`;

const UPSERT = `
INSERT INTO users (kick_user_id, name, avatar_url, first_seen, last_login)
VALUES (?, ?, ?, ?, ?)
ON CONFLICT(kick_user_id) DO UPDATE SET
  name       = excluded.name,
  avatar_url = excluded.avatar_url,
  last_login = excluded.last_login
`;

/**
 * Open (or create) the registry at `path` and return its small surface.
 * `db` is exposed for schema/row introspection in tests; production code should
 * use only `upsertUser` and `close`.
 * @param {string} path filesystem path or ':memory:'
 */
export function openDatabase(path) {
  const db = new DatabaseSync(path);
  db.exec(SCHEMA);
  const upsert = db.prepare(UPSERT);

  return {
    db,
    /**
     * Best-effort identity write. Refreshes name/avatar_url/last_login on a
     * repeat login while preserving first_seen. Never receives a token.
     */
    upsertUser(profile) {
      const now = new Date().toISOString();
      upsert.run(
        String(profile.userId),
        profile.name ?? null,
        profile.avatarUrl ?? null,
        now,
        now,
      );
    },
    close() {
      db.close();
    },
  };
}
