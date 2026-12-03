-- Share links (OpenSubsonic createShare and friends). A share is a fixed list of
-- songs, taken when it is made, that anyone with its link can play at /share/<id>
-- until it expires. The id is the secret: 128 random bits.
CREATE TABLE share (
  id TEXT PRIMARY KEY,
  owner_id INTEGER NOT NULL REFERENCES user(id) ON DELETE CASCADE,
  description TEXT,
  created_at INTEGER NOT NULL,
  expires_at INTEGER,          -- NULL: never
  last_visited_at INTEGER,
  visit_count INTEGER NOT NULL DEFAULT 0);
CREATE INDEX share_owner ON share(owner_id);
CREATE TABLE share_entry (
  share_id TEXT NOT NULL REFERENCES share(id) ON DELETE CASCADE,
  position INTEGER NOT NULL,
  track_id TEXT NOT NULL,      -- no foreign key: a song that goes away is skipped
  PRIMARY KEY (share_id, position));
