PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS nodes (
    id       INTEGER PRIMARY KEY AUTOINCREMENT,
    parent   INTEGER REFERENCES nodes(id) ON DELETE CASCADE,
    name     TEXT    NOT NULL,
    kind     TEXT    NOT NULL CHECK (kind IN ('file','dir')),
    mode     INTEGER NOT NULL DEFAULT 420,
    size     INTEGER NOT NULL DEFAULT 0 CHECK (size >= 0),
    content  BLOB,
    ctime    INTEGER NOT NULL,
    mtime    INTEGER NOT NULL,
    UNIQUE(parent, name),
    CHECK ((kind = 'dir'  AND content IS NULL AND size = 0)
        OR (kind = 'file'))
);

INSERT OR IGNORE INTO nodes(id, parent, name, kind, mode, size, content, ctime, mtime)
VALUES (1, NULL, '', 'dir', 493, 0, NULL,
        strftime('%s','now'), strftime('%s','now'));