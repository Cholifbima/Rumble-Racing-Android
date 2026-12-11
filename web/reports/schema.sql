CREATE TABLE IF NOT EXISTS reports (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  created INTEGER NOT NULL,          -- seconds
  version TEXT, phone TEXT, android TEXT, text TEXT, track TEXT,
  data TEXT NOT NULL,                -- everything the game sent, JSON
  done INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS shots (id INTEGER PRIMARY KEY, png BLOB NOT NULL);
CREATE TABLE IF NOT EXISTS captures (id INTEGER NOT NULL, part INTEGER NOT NULL, parts INTEGER NOT NULL, bytes BLOB NOT NULL, PRIMARY KEY (id, part)); -- GS capture of a Visual report
CREATE TABLE IF NOT EXISTS hits (who TEXT, created INTEGER);   -- rate limit; who is a salted hash, kept one hour
CREATE INDEX IF NOT EXISTS hits_created ON hits (created);
