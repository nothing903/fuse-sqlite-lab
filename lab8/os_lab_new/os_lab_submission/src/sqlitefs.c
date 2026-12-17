#define FUSE_USE_VERSION 31
#define _FILE_OFFSET_BITS 64

#include <fuse3/fuse.h>
#include <sqlite3.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define MAX_FILE_SIZE (8LL * 1024 * 1024)

static sqlite3 *db = NULL;

static int sql_exec(const char *sql) {
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "SQLite exec: %s\n", err ? err : sqlite3_errmsg(db));
        sqlite3_free(err);
        return -EIO;
    }
    return 0;
}

static int map_sqlite(int rc) {
    if (rc == SQLITE_CONSTRAINT) {
        int ext = sqlite3_extended_errcode(db);
        if (ext == SQLITE_CONSTRAINT_UNIQUE || ext == SQLITE_CONSTRAINT_PRIMARYKEY)
            return -EEXIST;
        if (ext == SQLITE_CONSTRAINT_CHECK || ext == SQLITE_CONSTRAINT_NOTNULL)
            return -EINVAL;
        if (ext == SQLITE_CONSTRAINT_FOREIGNKEY)
            return -ENOENT;
        return -EINVAL;
    }
    if (rc == SQLITE_NOMEM || rc == SQLITE_FULL) return -ENOSPC;
    if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) return -EBUSY;
    return -EIO;
}

static int split_path(const char *path, char **parent, char **name) {
    if (!path || path[0] != '/') return -EINVAL;
    if (strcmp(path, "/") == 0) {
        *parent = strdup("/");
        *name   = strdup("");
        return (*parent && *name) ? 0 : -ENOMEM;
    }
    char *copy = strdup(path);
    if (!copy) return -ENOMEM;
    size_t n = strlen(copy);
    while (n > 1 && copy[n - 1] == '/') copy[--n] = '\0';
    char *slash = strrchr(copy, '/');
    if (!slash) { free(copy); return -EINVAL; }
    *name = strdup(slash + 1);
    if (slash == copy) *parent = strdup("/");
    else { *slash = '\0'; *parent = strdup(copy); }
    free(copy);
    if (!*parent || !*name) { free(*parent); free(*name); return -ENOMEM; }
    if (!**name || strcmp(*name, ".") == 0 || strcmp(*name, "..") == 0) {
        free(*parent); free(*name); return -EINVAL;
    }
    return 0;
}

static int find_id(const char *path, sqlite3_int64 *id, char *kind, sqlite3_int64 *size) {
    if (strcmp(path, "/") == 0) {
        *id = 1;
        if (kind) *kind = 'd';
        if (size) *size = 0;
        return 0;
    }
    char *parent = NULL, *name = NULL;
    int e = split_path(path, &parent, &name);
    if (e) return e;
    sqlite3_int64 pid;
    e = find_id(parent, &pid, NULL, NULL);
    free(parent);
    if (e) { free(name); return e; }
    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2(db,
        "SELECT id, kind, size FROM nodes WHERE parent=?1 AND name=?2",
        -1, &st, NULL);
    if (rc != SQLITE_OK) { free(name); return -EIO; }
    sqlite3_bind_int64(st, 1, pid);
    sqlite3_bind_text(st, 2, name, -1, SQLITE_TRANSIENT);
    rc = sqlite3_step(st);
    free(name);
    if (rc == SQLITE_DONE) { sqlite3_finalize(st); return -ENOENT; }
    if (rc != SQLITE_ROW)  { sqlite3_finalize(st); return -EIO; }
    *id = sqlite3_column_int64(st, 0);
    if (kind) *kind = (sqlite3_column_text(st, 1)[0] == 'd') ? 'd' : 'f';
    if (size) *size = sqlite3_column_int64(st, 2);
    sqlite3_finalize(st);
    return 0;
}

static int require_dir(sqlite3_int64 id) {
    sqlite3_stmt *q = NULL;
    if (sqlite3_prepare_v2(db, "SELECT kind FROM nodes WHERE id=?1", -1, &q, NULL)
        != SQLITE_OK) return -EIO;
    sqlite3_bind_int64(q, 1, id);
    int rc = sqlite3_step(q);
    int res;
    if (rc == SQLITE_ROW) {
        res = (sqlite3_column_text(q, 0)[0] == 'd') ? 0 : -ENOTDIR;
    } else if (rc == SQLITE_DONE) {
        res = -ENOENT;
    } else {
        res = -EIO;
    }
    sqlite3_finalize(q);
    return res;
}

static int insert_node(const char *path, const char *kind, mode_t mode) {
    char *parent = NULL, *name = NULL;
    int e = split_path(path, &parent, &name);
    if (e) return e;
    sqlite3_int64 pid;
    e = find_id(parent, &pid, NULL, NULL);
    free(parent);
    if (e) { free(name); return e; }
    e = require_dir(pid);
    if (e) { free(name); return e; }

    sqlite3_stmt *chk = NULL;
    if (sqlite3_prepare_v2(db,
        "SELECT 1 FROM nodes WHERE parent=?1 AND name=?2", -1, &chk, NULL)
        != SQLITE_OK) { free(name); return -EIO; }
    sqlite3_bind_int64(chk, 1, pid);
    sqlite3_bind_text(chk, 2, name, -1, SQLITE_TRANSIENT);
    int rc = sqlite3_step(chk);
    sqlite3_finalize(chk);
    if (rc == SQLITE_ROW) { free(name); return -EEXIST; }
    if (rc != SQLITE_DONE) { free(name); return -EIO; }

    sqlite3_stmt *q = NULL;
    if (sqlite3_prepare_v2(db,
        "INSERT INTO nodes(parent, name, kind, mode, size, content, ctime, mtime)"
        " VALUES(?1, ?2, ?3, ?4, 0, ?5, strftime('%s','now'), strftime('%s','now'))",
        -1, &q, NULL) != SQLITE_OK) { free(name); return -EIO; }
    sqlite3_bind_int64(q, 1, pid);
    sqlite3_bind_text(q, 2, name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(q, 3, kind, -1, SQLITE_STATIC);
    sqlite3_bind_int(q, 4, (int)(mode & 07777));
    if (strcmp(kind, "file") == 0)
        sqlite3_bind_blob(q, 5, "", 0, SQLITE_STATIC);
    else
        sqlite3_bind_null(q, 5);

    rc = sqlite3_step(q);
    sqlite3_finalize(q);
    free(name);
    return (rc == SQLITE_DONE) ? 0 : map_sqlite(rc);
}

static int fs_getattr(const char *path, struct stat *st, struct fuse_file_info *fi) {
    (void)fi;
    memset(st, 0, sizeof(*st));
    sqlite3_int64 id, size; char kind;
    int e = find_id(path, &id, &kind, &size);
    if (e) return e;
    sqlite3_stmt *q = NULL;
    if (sqlite3_prepare_v2(db,
        "SELECT mode, ctime, mtime FROM nodes WHERE id=?1", -1, &q, NULL)
        != SQLITE_OK) return -EIO;
    sqlite3_bind_int64(q, 1, id);
    if (sqlite3_step(q) != SQLITE_ROW) { sqlite3_finalize(q); return -EIO; }
    mode_t mode = (mode_t)sqlite3_column_int(q, 0);
    time_t ct   = (time_t)sqlite3_column_int64(q, 1);
    time_t mt   = (time_t)sqlite3_column_int64(q, 2);
    sqlite3_finalize(q);
    st->st_ino     = (ino_t)id;
    st->st_uid     = getuid();
    st->st_gid     = getgid();
    st->st_mode    = (kind == 'd' ? S_IFDIR : S_IFREG) | mode;
    st->st_nlink   = (kind == 'd') ? 2 : 1;
    st->st_size    = (off_t)size;
    st->st_blksize = 4096;
    st->st_blocks  = (blkcnt_t)((size + 511) / 512);
    st->st_ctime   = ct;
    st->st_mtime   = mt;
    st->st_atime   = mt;
    return 0;
}

static int fs_readdir(const char *path, void *buf, fuse_fill_dir_t filler,
                      off_t off, struct fuse_file_info *fi,
                      enum fuse_readdir_flags flags) {
    (void)off; (void)fi; (void)flags;
    sqlite3_int64 id; char kind;
    int e = find_id(path, &id, &kind, NULL);
    if (e) return e;
    if (kind != 'd') return -ENOTDIR;
    if (filler(buf, ".",  NULL, 0, 0)) return 0;
    if (filler(buf, "..", NULL, 0, 0)) return 0;
    sqlite3_stmt *q = NULL;
    if (sqlite3_prepare_v2(db,
        "SELECT name FROM nodes WHERE parent=?1 ORDER BY name",
        -1, &q, NULL) != SQLITE_OK) return -EIO;
    sqlite3_bind_int64(q, 1, id);
    int rc;
    while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
        const char *name = (const char *)sqlite3_column_text(q, 0);
        if (filler(buf, name, NULL, 0, 0)) break;
    }
    sqlite3_finalize(q);
    return (rc == SQLITE_DONE || rc == SQLITE_ROW) ? 0 : -EIO;
}

static int fs_mkdir(const char *path, mode_t mode) {
    int e = sql_exec("BEGIN IMMEDIATE");
    if (e) return e;
    e = insert_node(path, "dir", mode);
    if (e) { sql_exec("ROLLBACK"); return e; }
    return sql_exec("COMMIT");
}

static int fs_rmdir(const char *path) {
    if (strcmp(path, "/") == 0) return -EBUSY;
    sqlite3_int64 id; char kind;
    int e = find_id(path, &id, &kind, NULL);
    if (e) return e;
    if (kind != 'd') return -ENOTDIR;
    e = sql_exec("BEGIN IMMEDIATE");
    if (e) return e;
    sqlite3_stmt *q = NULL;
    if (sqlite3_prepare_v2(db,
        "SELECT 1 FROM nodes WHERE parent=?1 LIMIT 1", -1, &q, NULL)
        != SQLITE_OK) { sql_exec("ROLLBACK"); return -EIO; }
    sqlite3_bind_int64(q, 1, id);
    int rc = sqlite3_step(q);
    sqlite3_finalize(q);
    if (rc == SQLITE_ROW) { sql_exec("ROLLBACK"); return -ENOTEMPTY; }
    if (rc != SQLITE_DONE) { sql_exec("ROLLBACK"); return -EIO; }
    if (sqlite3_prepare_v2(db,
        "DELETE FROM nodes WHERE id=?1", -1, &q, NULL) != SQLITE_OK) {
        sql_exec("ROLLBACK"); return -EIO;
    }
    sqlite3_bind_int64(q, 1, id);
    rc = sqlite3_step(q);
    sqlite3_finalize(q);
    if (rc != SQLITE_DONE) { sql_exec("ROLLBACK"); return -EIO; }
    return sql_exec("COMMIT");
}

static int fs_create(const char *path, mode_t mode, struct fuse_file_info *fi) {
    (void)fi;
    int e = sql_exec("BEGIN IMMEDIATE");
    if (e) return e;
    e = insert_node(path, "file", mode);
    if (e) { sql_exec("ROLLBACK"); return e; }
    return sql_exec("COMMIT");
}

static int fs_open(const char *path, struct fuse_file_info *fi) {
    (void)fi;
    sqlite3_int64 id; char kind;
    int e = find_id(path, &id, &kind, NULL);
    if (e) return e;
    return (kind == 'd') ? -EISDIR : 0;
}

static int fs_read(const char *path, char *buf, size_t size, off_t offset,
                   struct fuse_file_info *fi) {
    (void)fi;
    if (offset < 0) return -EINVAL;
    sqlite3_int64 id, fsize; char kind;
    int e = find_id(path, &id, &kind, &fsize);
    if (e) return e;
    if (kind == 'd') return -EISDIR;
    if ((sqlite3_int64)offset >= fsize || size == 0) return 0;
    if ((sqlite3_int64)size > fsize - offset) size = (size_t)(fsize - offset);
    sqlite3_stmt *q = NULL;
    if (sqlite3_prepare_v2(db,
        "SELECT substr(content, ?2, ?3) FROM nodes WHERE id=?1",
        -1, &q, NULL) != SQLITE_OK) return -EIO;
    sqlite3_bind_int64(q, 1, id);
    sqlite3_bind_int64(q, 2, (sqlite3_int64)offset + 1);
    sqlite3_bind_int64(q, 3, (sqlite3_int64)size);
    int rc = sqlite3_step(q);
    if (rc != SQLITE_ROW) { sqlite3_finalize(q); return -EIO; }
    const void *blob = sqlite3_column_blob(q, 0);
    int bytes = sqlite3_column_bytes(q, 0);
    if (bytes > 0 && blob) memcpy(buf, blob, (size_t)bytes);
    sqlite3_finalize(q);
    return bytes;
}

static int fs_write(const char *path, const char *buf, size_t size, off_t offset,
                    struct fuse_file_info *fi) {
    (void)fi;
    if (size == 0) return 0;
    if (offset < 0) return -EINVAL;
    if ((uint64_t)offset > (uint64_t)MAX_FILE_SIZE ||
        size > (size_t)MAX_FILE_SIZE ||
        (uint64_t)offset + (uint64_t)size > (uint64_t)MAX_FILE_SIZE)
        return -EFBIG;
    sqlite3_int64 id, oldsize; char kind;
    int e = find_id(path, &id, &kind, &oldsize);
    if (e) return e;
    if (kind == 'd') return -EISDIR;
    sqlite3_int64 newsize = oldsize;
    if ((sqlite3_int64)offset + (sqlite3_int64)size > newsize)
        newsize = (sqlite3_int64)offset + (sqlite3_int64)size;
    if (newsize > MAX_FILE_SIZE) return -EFBIG;
    unsigned char *data = calloc((size_t)(newsize ? newsize : 1), 1);
    if (!data) return -ENOMEM;
    sqlite3_stmt *q = NULL;
    if (sqlite3_prepare_v2(db,
        "SELECT content FROM nodes WHERE id=?1", -1, &q, NULL) != SQLITE_OK) {
        free(data); return -EIO;
    }
    sqlite3_bind_int64(q, 1, id);
    if (sqlite3_step(q) == SQLITE_ROW) {
        const void *old = sqlite3_column_blob(q, 0);
        int n = sqlite3_column_bytes(q, 0);
        if (old && n > 0) {
            size_t keep = (size_t)n < (size_t)newsize ? (size_t)n : (size_t)newsize;
            memcpy(data, old, keep);
        }
    }
    sqlite3_finalize(q);
    memcpy(data + offset, buf, size);
    e = sql_exec("BEGIN IMMEDIATE");
    if (e) { free(data); return e; }
    if (sqlite3_prepare_v2(db,
        "UPDATE nodes SET content=?2, size=?3, mtime=strftime('%s','now') WHERE id=?1",
        -1, &q, NULL) != SQLITE_OK) {
        free(data); sql_exec("ROLLBACK"); return -EIO;
    }
    sqlite3_bind_int64(q, 1, id);
    sqlite3_bind_blob64(q, 2, data, (sqlite3_uint64)newsize, SQLITE_TRANSIENT);
    sqlite3_bind_int64(q, 3, newsize);
    int rc = sqlite3_step(q);
    sqlite3_finalize(q);
    free(data);
    if (rc != SQLITE_DONE) { sql_exec("ROLLBACK"); return map_sqlite(rc); }
    e = sql_exec("COMMIT");
    return e ? e : (int)size;
}

static int fs_truncate(const char *path, off_t size, struct fuse_file_info *fi) {
    (void)fi;
    if (size < 0) return -EINVAL;
    if (size > MAX_FILE_SIZE) return -EFBIG;
    sqlite3_int64 id, oldsize; char kind;
    int e = find_id(path, &id, &kind, &oldsize);
    if (e) return e;
    if (kind == 'd') return -EISDIR;
    unsigned char *data = calloc((size_t)(size ? size : 1), 1);
    if (!data) return -ENOMEM;
    if (size > 0) {
        sqlite3_stmt *q = NULL;
        if (sqlite3_prepare_v2(db,
            "SELECT content FROM nodes WHERE id=?1", -1, &q, NULL) != SQLITE_OK) {
            free(data); return -EIO;
        }
        sqlite3_bind_int64(q, 1, id);
        if (sqlite3_step(q) == SQLITE_ROW) {
            const void *old = sqlite3_column_blob(q, 0);
            int n = sqlite3_column_bytes(q, 0);
            if (old && n > 0) {
                size_t keep = (size_t)n < (size_t)size ? (size_t)n : (size_t)size;
                memcpy(data, old, keep);
            }
        }
        sqlite3_finalize(q);
    }
    e = sql_exec("BEGIN IMMEDIATE");
    if (e) { free(data); return e; }
    sqlite3_stmt *q = NULL;
    if (sqlite3_prepare_v2(db,
        "UPDATE nodes SET content=?2, size=?3, mtime=strftime('%s','now') WHERE id=?1",
        -1, &q, NULL) != SQLITE_OK) {
        free(data); sql_exec("ROLLBACK"); return -EIO;
    }
    sqlite3_bind_int64(q, 1, id);
    sqlite3_bind_blob64(q, 2, data, (sqlite3_uint64)size, SQLITE_TRANSIENT);
    sqlite3_bind_int64(q, 3, size);
    int rc = sqlite3_step(q);
    sqlite3_finalize(q);
    free(data);
    if (rc != SQLITE_DONE) { sql_exec("ROLLBACK"); return map_sqlite(rc); }
    return sql_exec("COMMIT");
}

static int fs_unlink(const char *path) {
    sqlite3_int64 id; char kind;
    int e = find_id(path, &id, &kind, NULL);
    if (e) return e;
    if (kind == 'd') return -EISDIR;
    e = sql_exec("BEGIN IMMEDIATE");
    if (e) return e;
    sqlite3_stmt *q = NULL;
    if (sqlite3_prepare_v2(db,
        "DELETE FROM nodes WHERE id=?1", -1, &q, NULL) != SQLITE_OK) {
        sql_exec("ROLLBACK"); return -EIO;
    }
    sqlite3_bind_int64(q, 1, id);
    int rc = sqlite3_step(q);
    sqlite3_finalize(q);
    if (rc != SQLITE_DONE) { sql_exec("ROLLBACK"); return -EIO; }
    return sql_exec("COMMIT");
}

static int fs_rename(const char *from, const char *to, unsigned int flags) {
    if (flags != 0) return -EINVAL;
    if (strcmp(from, "/") == 0) return -EBUSY;
    sqlite3_int64 sid; char kind;
    int e = find_id(from, &sid, &kind, NULL);
    if (e) return e;
    char *new_parent = NULL, *new_name = NULL;
    e = split_path(to, &new_parent, &new_name);
    if (e) return e;
    sqlite3_int64 npid;
    e = find_id(new_parent, &npid, NULL, NULL);
    free(new_parent);
    if (e) { free(new_name); return e; }
    e = require_dir(npid);
    if (e) { free(new_name); return e; }
    e = sql_exec("BEGIN IMMEDIATE");
    if (e) { free(new_name); return e; }
    sqlite3_int64 did; char dkind;
    int ex = find_id(to, &did, &dkind, NULL);
    if (ex == 0) {
        if (did == sid) { free(new_name); sql_exec("ROLLBACK"); return 0; }
        if (dkind == 'd') {
            sqlite3_stmt *cnt = NULL;
            sqlite3_prepare_v2(db,
                "SELECT 1 FROM nodes WHERE parent=?1 LIMIT 1", -1, &cnt, NULL);
            sqlite3_bind_int64(cnt, 1, did);
            int r = sqlite3_step(cnt);
            sqlite3_finalize(cnt);
            if (r == SQLITE_ROW) {
                free(new_name); sql_exec("ROLLBACK"); return -ENOTEMPTY;
            }
        }
        sqlite3_stmt *del = NULL;
        sqlite3_prepare_v2(db, "DELETE FROM nodes WHERE id=?1", -1, &del, NULL);
        sqlite3_bind_int64(del, 1, did);
        sqlite3_step(del);
        sqlite3_finalize(del);
    }
    sqlite3_stmt *up = NULL;
    if (sqlite3_prepare_v2(db,
        "UPDATE nodes SET parent=?1, name=?2, mtime=strftime('%s','now') WHERE id=?3",
        -1, &up, NULL) != SQLITE_OK) {
        free(new_name); sql_exec("ROLLBACK"); return -EIO;
    }
    sqlite3_bind_int64(up, 1, npid);
    sqlite3_bind_text(up, 2, new_name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(up, 3, sid);
    int rc = sqlite3_step(up);
    sqlite3_finalize(up);
    free(new_name);
    if (rc != SQLITE_DONE) { sql_exec("ROLLBACK"); return map_sqlite(rc); }
    return sql_exec("COMMIT");
}

static int fs_statfs(const char *path, struct statvfs *st) {
    (void)path;
    memset(st, 0, sizeof(*st));
    st->f_bsize   = 4096;
    st->f_frsize  = 4096;
    st->f_namemax = 255;
    st->f_blocks  = 1024 * 1024;
    st->f_bfree   = st->f_bavail = st->f_blocks;
    st->f_files   = 1000000;
    st->f_ffree   = st->f_favail = st->f_files;
    return 0;
}

static void *fs_init(struct fuse_conn_info *conn, struct fuse_config *cfg) {
    (void)conn;
    cfg->kernel_cache   = 0;
    cfg->entry_timeout  = 0;
    cfg->attr_timeout   = 0;
    cfg->negative_timeout = 0;
    return NULL;
}

static void fs_destroy(void *private_data) {
    (void)private_data;
    if (db) { sqlite3_close(db); db = NULL; }
}

static const struct fuse_operations ops = {
    .getattr  = fs_getattr,
    .readdir  = fs_readdir,
    .mkdir    = fs_mkdir,
    .rmdir    = fs_rmdir,
    .create   = fs_create,
    .open     = fs_open,
    .read     = fs_read,
    .write    = fs_write,
    .truncate = fs_truncate,
    .unlink   = fs_unlink,
    .rename   = fs_rename,
    .statfs   = fs_statfs,
    .init     = fs_init,
    .destroy  = fs_destroy,
};

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t r = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[r] = '\0';
    return buf;
}

int main(int argc, char *argv[]) {
    const char *db_path = "./data.sqlite";
    char **fargv = calloc((size_t)argc + 1, sizeof(char *));
    int fargc = 0;
    if (!fargv) return 1;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--db") == 0 && i + 1 < argc) {
            db_path = argv[++i];
        } else {
            fargv[fargc++] = argv[i];
        }
    }
    if (sqlite3_open(db_path, &db) != SQLITE_OK) {
        fprintf(stderr, "Cannot open DB %s: %s\n", db_path, sqlite3_errmsg(db));
        free(fargv); return 1;
    }
    sqlite3_busy_timeout(db, 5000);
    if (sql_exec("PRAGMA foreign_keys=ON;") ||
        sql_exec("PRAGMA journal_mode=WAL;") ||
        sql_exec("PRAGMA synchronous=FULL;")) {
        sqlite3_close(db); free(fargv); return 1;
    }
    const char *schema_path = getenv("SQLITEFS_SCHEMA");
    if (!schema_path || !*schema_path) schema_path = "sql/schema.sql";
    char *schema = read_file(schema_path);
    if (!schema) {
        fprintf(stderr, "Cannot read schema file: %s\n", schema_path);
        sqlite3_close(db); free(fargv); return 1;
    }
    if (sql_exec(schema)) {
        free(schema); sqlite3_close(db); free(fargv); return 1;
    }
    free(schema);
    int ret = fuse_main(fargc, fargv, &ops, NULL);
    if (db) { sqlite3_close(db); db = NULL; }
    free(fargv);
    return ret;
}