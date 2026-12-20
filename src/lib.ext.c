#include <lmdb.h>
#include <errno.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>
#include "rts/rts.h"

// LMDB normally uses TLS (thread local storage) for some stuff, which is why
// LMDB normally should run on one thread and one thread can only open one LMDB
// database at a time. It's basically as a convenience, like there is nothing to
// clean up on thread destruction since it's in TLS, and I think sometimes as a
// slight optimization. It doesn't really do much for us in Acton since we have
// our own ways of cleaning up and need to interop well with the actor / thread
// semantics, essentially that actors can migrate between threads and a thread
// might run any actor so its ultimately forbidden to rely on TLS - programs
// shouild only rely on actor state!

static struct B_ValueError lmdbQ_libQ_path_nul_error =
    STATIC_EXCEPTION(B_ValueError, "path contains a NUL byte");

void lmdbQ_libQ___ext_init__() {
}

static void raise_lmdb_error(const char *op, int rc) {
    char error_buf[256];
    snprintf(error_buf, sizeof(error_buf), "%s: %s (%d)", op, mdb_strerror(rc), rc);
    switch (rc) {
    case MDB_KEYEXIST: RAISE(lmdbQ_libQ_KeyExistsError, actStrFromCStringCopy(error_buf));
    case MDB_NOTFOUND: RAISE(lmdbQ_libQ_NotFoundError, actStrFromCStringCopy(error_buf));
    case MDB_PAGE_NOTFOUND: RAISE(lmdbQ_libQ_PageNotFoundError, actStrFromCStringCopy(error_buf));
    case MDB_CORRUPTED: RAISE(lmdbQ_libQ_CorruptedError, actStrFromCStringCopy(error_buf));
    case MDB_PANIC: RAISE(lmdbQ_libQ_PanicError, actStrFromCStringCopy(error_buf));
    case MDB_VERSION_MISMATCH: RAISE(lmdbQ_libQ_VersionMismatchError, actStrFromCStringCopy(error_buf));
    case MDB_INVALID: RAISE(lmdbQ_libQ_InvalidError, actStrFromCStringCopy(error_buf));
    case MDB_MAP_FULL: RAISE(lmdbQ_libQ_MapFullError, actStrFromCStringCopy(error_buf));
    case MDB_DBS_FULL: RAISE(lmdbQ_libQ_DbsFullError, actStrFromCStringCopy(error_buf));
    case MDB_READERS_FULL: RAISE(lmdbQ_libQ_ReadersFullError, actStrFromCStringCopy(error_buf));
    case MDB_TLS_FULL: RAISE(lmdbQ_libQ_TlsFullError, actStrFromCStringCopy(error_buf));
    case MDB_TXN_FULL: RAISE(lmdbQ_libQ_TxnFullError, actStrFromCStringCopy(error_buf));
    case MDB_CURSOR_FULL: RAISE(lmdbQ_libQ_CursorFullError, actStrFromCStringCopy(error_buf));
    case MDB_PAGE_FULL: RAISE(lmdbQ_libQ_PageFullError, actStrFromCStringCopy(error_buf));
    case MDB_MAP_RESIZED: RAISE(lmdbQ_libQ_MapResizedError, actStrFromCStringCopy(error_buf));
    case MDB_INCOMPATIBLE: RAISE(lmdbQ_libQ_IncompatibleError, actStrFromCStringCopy(error_buf));
    case MDB_BAD_RSLOT: RAISE(lmdbQ_libQ_BadRslotError, actStrFromCStringCopy(error_buf));
    case MDB_BAD_DBI: RAISE(lmdbQ_libQ_BadDbiError, actStrFromCStringCopy(error_buf));
    case MDB_BAD_TXN: RAISE(lmdbQ_libQ_BadTxnError, actStrFromCStringCopy(error_buf));
    case MDB_BAD_VALSIZE: RAISE(lmdbQ_libQ_BadValsizeError, actStrFromCStringCopy(error_buf));
    case EACCES: RAISE(lmdbQ_libQ_ReadonlyError, actStrFromCStringCopy(error_buf));
    case EINVAL: RAISE(lmdbQ_libQ_InvalidParameterError, actStrFromCStringCopy(error_buf));
    case EAGAIN: RAISE(lmdbQ_libQ_LockError, actStrFromCStringCopy(error_buf));
    case ENOMEM: RAISE(lmdbQ_libQ_MemoryError, actStrFromCStringCopy(error_buf));
    case ENOSPC: RAISE(lmdbQ_libQ_DiskError, actStrFromCStringCopy(error_buf));
    default: RAISE(lmdbQ_libQ_Error, actStrFromCStringCopy(error_buf));
    }
}

// The environment, transaction and cursor handles are C memory from LMDB.
// Acton keeps them in ?cptr values, which a restore from the database and
// deserialize give back as None, so NULL here: a closed handle. Using one
// raises InvalidStateError, closing or aborting one does nothing.
static MDB_env *lmdb_env(void *env) {
    if (env == NULL)
        RAISE(lmdbQ_libQ_InvalidStateError, actStrFromCString("Database is closed"));
    return env;
}

static MDB_txn *lmdb_txn(void *txn) {
    if (txn == NULL)
        RAISE(lmdbQ_libQ_InvalidStateError, actStrFromCString("Transaction is closed"));
    return txn;
}

static MDB_cursor *lmdb_cursor(void *cursor) {
    if (cursor == NULL)
        RAISE(lmdbQ_libQ_InvalidStateError, actStrFromCString("Cursor is closed"));
    return cursor;
}

static struct B_MemoryError lmdbQ_libQ_copy_failed_error =
    STATIC_EXCEPTION(B_MemoryError, "Unable to copy a key or value");

// Points v at the nbytes bytes of b. A node is copied to malloc memory, which
// is stored in *copy for the caller to free once LMDB has read it. If the copy
// cannot be allocated, this frees held, a copy the caller made before, and
// raises MemoryError.
static void lmdb_val(MDB_val *v, B_bytes b, unsigned char **copy, unsigned char *held) {
    v->mv_size = (size_t)b->nbytes;
    if (b->bytes != NULL) {
        v->mv_data = b->bytes;
        return;
    }
    *copy = malloc(v->mv_size);
    if (*copy == NULL) {
        free(held);
        RAISE_EXC(&lmdbQ_libQ_copy_failed_error);
    }
    actBytesCopyTo(*copy, b);
    v->mv_data = *copy;
}

/* Method dispatch target for proc def _pin_affinity() in WriteTransaction */
$R lmdbQ_libQ_WriteTransactionD__pin_affinityG_local(lmdbQ_libQ_WriteTransaction self, $Cont c$cont) {
    pin_actor_affinity();
    WorkerCtx wctx = GET_WCTX();
    long wtid = SHARED_RQ;
    if (wctx != NULL) {
        wtid = wctx->id;
    }
    return $R_CONT(c$cont, to$int(wtid));
}

/* Method dispatch target for proc def _set_affinity(wtid: int) in WriteCursor */
$R lmdbQ_libQ_WriteCursorD__set_affinityG_local(lmdbQ_libQ_WriteCursor self, $Cont c$cont, int64_t wtid) {
    set_actor_affinity((int)wtid);
    return $R_CONT(c$cont, B_None);
}

B_str lmdbQ_libQ_version() {
    char version_str[128];
    int major, minor, patch;
    const char *version = mdb_version(&major, &minor, &patch);

    snprintf(version_str, sizeof(version_str), "%s (%d.%d.%d)",
             version, major, minor, patch);

    return actStrFromCStringCopy(version_str);
}

B_tuple lmdbQ_libQ__env_create_and_open(B_str path, int64_t max_size) {
    MDB_env *env;
    MDB_dbi dbi;
    MDB_txn *txn;
    int rc;

    // Converted first, so that a NUL in the path raises before there is an
    // environment to close
    const char* cpath = actStrToCString(path, &lmdbQ_libQ_path_nul_error);

    // Create environment
    rc = mdb_env_create(&env);
    if (rc != 0) {
        raise_lmdb_error("mdb_env_create", rc);
    }

    // Set map size - this is safe even when reopening an existing database
    // LMDB will use the larger of the specified size and the existing size
    rc = mdb_env_set_mapsize(env, (size_t)max_size);
    if (rc != 0) {
        mdb_env_close(env);
        raise_lmdb_error("mdb_env_set_mapsize", rc);
    }

    // Open environment
    // Create directory if it doesn't exist
    mkdir(cpath, 0755);

    // Use MDB_NOTLS to avoid thread-local storage, which is fundamentally
    // incompatible with Acton RTS worker and actor scheduling semantics
    rc = mdb_env_open(env, cpath, MDB_NOTLS, 0664);
    if (rc != 0) {
        mdb_env_close(env);
        raise_lmdb_error("mdb_env_open", rc);
    }

    // Open database - use a read-write transaction
    rc = mdb_txn_begin(env, NULL, 0, &txn);
    if (rc != 0) {
        mdb_env_close(env);
        raise_lmdb_error("mdb_txn_begin(open)", rc);
    }

    // Open the default database (NULL name)
    // For the default (unnamed) database, we should always use MDB_CREATE
    // as it's safe to use even if the database already exists
    rc = mdb_dbi_open(txn, NULL, MDB_CREATE, &dbi);
    if (rc != 0) {
        mdb_txn_abort(txn);
        mdb_env_close(env);
        raise_lmdb_error("mdb_dbi_open", rc);
    }

    rc = mdb_txn_commit(txn);
    if (rc != 0) {
        mdb_env_close(env);
        raise_lmdb_error("mdb_txn_commit(open)", rc);
    }

    // Get max key size for this environment
    int max_key_size = mdb_env_get_maxkeysize(env);

    // Return (env, dbi, max_key_size) as tuple, with env boxed as a cptr
    return $NEWTUPLE(3, toB_cptr(env), to$int((int)dbi), to$int(max_key_size));
}

B_NoneType lmdbQ_libQ__put($WORD env_ptr, int64_t dbi, B_bytes key, B_bytes value) {
    MDB_env *env = lmdb_env(env_ptr);
    MDB_txn *txn;
    MDB_val mkey, mval;
    unsigned char *key_copy = NULL, *value_copy = NULL;
    int rc;

    // Read before the transaction begins, which a MemoryError would leave
    // open
    lmdb_val(&mkey, key, &key_copy, NULL);
    lmdb_val(&mval, value, &value_copy, key_copy);

    rc = mdb_txn_begin(env, NULL, 0, &txn);
    if (rc != 0) {
        free(key_copy);
        free(value_copy);
        raise_lmdb_error("mdb_txn_begin(put)", rc);
    }

    rc = mdb_put(txn, (MDB_dbi)dbi, &mkey, &mval, 0);
    free(key_copy);
    free(value_copy);
    if (rc != 0) {
        mdb_txn_abort(txn);
        raise_lmdb_error("mdb_put", rc);
    }

    rc = mdb_txn_commit(txn);
    if (rc != 0) {
        raise_lmdb_error("mdb_txn_commit(put)", rc);
    }

    return B_None;
}

B_bytes lmdbQ_libQ__get($WORD env_ptr, int64_t dbi, B_bytes key) {
    MDB_env *env = lmdb_env(env_ptr);
    MDB_txn *txn;
    MDB_val mkey, mval;
    unsigned char *key_copy = NULL;
    int rc;

    // Read before the transaction begins, which a MemoryError would leave
    // open
    lmdb_val(&mkey, key, &key_copy, NULL);

    rc = mdb_txn_begin(env, NULL, MDB_RDONLY, &txn);
    if (rc != 0) {
        free(key_copy);
        raise_lmdb_error("mdb_txn_begin(get)", rc);
    }

    rc = mdb_get(txn, (MDB_dbi)dbi, &mkey, &mval);
    free(key_copy);

    if (rc == MDB_NOTFOUND) {
        mdb_txn_abort(txn);  // Safe to abort when no data returned
        return (B_bytes)B_None;
    } else if (rc != 0) {
        mdb_txn_abort(txn);  // Safe to abort when error occurred
        raise_lmdb_error("mdb_get", rc);
    }

    // Copy the data BEFORE aborting the transaction
    B_bytes result = actBytesFromCStringLengthCopy(mval.mv_data, mval.mv_size);
    mdb_txn_abort(txn);  // Now safe to abort after data is copied
    return result;
}

bool lmdbQ_libQ__delete($WORD env_ptr, int64_t dbi, B_bytes key) {
    MDB_env *env = lmdb_env(env_ptr);
    MDB_txn *txn;
    MDB_val mkey;
    unsigned char *key_copy = NULL;
    int rc;

    // Read before the transaction begins, which a MemoryError would leave
    // open
    lmdb_val(&mkey, key, &key_copy, NULL);

    rc = mdb_txn_begin(env, NULL, 0, &txn);
    if (rc != 0) {
        free(key_copy);
        raise_lmdb_error("mdb_txn_begin(delete)", rc);
    }

    rc = mdb_del(txn, (MDB_dbi)dbi, &mkey, NULL);
    free(key_copy);
    if (rc == MDB_NOTFOUND) {
        mdb_txn_abort(txn);
        return false;
    } else if (rc != 0) {
        mdb_txn_abort(txn);
        raise_lmdb_error("mdb_del", rc);
    }

    rc = mdb_txn_commit(txn);
    if (rc != 0) {
        raise_lmdb_error("mdb_txn_commit(delete)", rc);
    }

    return true;
}

B_NoneType lmdbQ_libQ__close($WORD env_ptr, int64_t dbi) {
    MDB_env *env = env_ptr;
    if (env == NULL)
        return B_None;
    // Force a synchronous flush to disk before closing
    int rc = mdb_env_sync(env, 1);
    if (rc != 0) {
        // Even if sync fails, we still close the environment
        mdb_env_close(env);
        raise_lmdb_error("mdb_env_sync", rc);
    }
    // Note: mdb_dbi_close is typically not needed for the default database
    // and closing the environment closes all databases
    mdb_env_close(env);
    return B_None;
}

// Transaction functions

$WORD lmdbQ_libQ__txn_begin_read($WORD env_ptr) {
    MDB_env *env = lmdb_env(env_ptr);
    MDB_txn *txn;
    int rc = mdb_txn_begin(env, NULL, MDB_RDONLY, &txn);
    if (rc != 0) {
        raise_lmdb_error("mdb_txn_begin(read)", rc);
    }
    return txn;
}

$WORD lmdbQ_libQ__txn_begin_write($WORD env_ptr) {
    MDB_env *env = lmdb_env(env_ptr);
    MDB_txn *txn;
    int rc = mdb_txn_begin(env, NULL, 0, &txn);
    if (rc != 0) {
        raise_lmdb_error("mdb_txn_begin(write)", rc);
    }
    return txn;
}

B_NoneType lmdbQ_libQ__txn_commit($WORD txn_ptr) {
    MDB_txn *txn = lmdb_txn(txn_ptr);
    int rc = mdb_txn_commit(txn);
    if (rc != 0) {
        raise_lmdb_error("mdb_txn_commit", rc);
    }
    return B_None;
}

B_NoneType lmdbQ_libQ__txn_abort($WORD txn_ptr) {
    MDB_txn *txn = txn_ptr;
    if (txn != NULL)
        mdb_txn_abort(txn);
    return B_None;
}

B_NoneType lmdbQ_libQ__txn_put($WORD txn_ptr, int64_t dbi, B_bytes key, B_bytes value) {
    MDB_txn *txn = lmdb_txn(txn_ptr);
    MDB_val mkey, mval;
    unsigned char *key_copy = NULL, *value_copy = NULL;

    lmdb_val(&mkey, key, &key_copy, NULL);
    lmdb_val(&mval, value, &value_copy, key_copy);

    int rc = mdb_put(txn, (MDB_dbi)dbi, &mkey, &mval, 0);
    free(key_copy);
    free(value_copy);
    if (rc != 0) {
        raise_lmdb_error("mdb_put(txn)", rc);
    }
    return B_None;
}

B_bytes lmdbQ_libQ__txn_get($WORD txn_ptr, int64_t dbi, B_bytes key) {
    MDB_txn *txn = lmdb_txn(txn_ptr);
    MDB_val mkey, mval;
    unsigned char *key_copy = NULL;

    lmdb_val(&mkey, key, &key_copy, NULL);

    int rc = mdb_get(txn, (MDB_dbi)dbi, &mkey, &mval);
    free(key_copy);
    if (rc == MDB_NOTFOUND) {
        return (B_bytes)B_None;
    } else if (rc != 0) {
        raise_lmdb_error("mdb_get(txn)", rc);
    }

    // Copy the data to return
    return actBytesFromCStringLengthCopy(mval.mv_data, mval.mv_size);
}

bool lmdbQ_libQ__txn_delete($WORD txn_ptr, int64_t dbi, B_bytes key) {
    MDB_txn *txn = lmdb_txn(txn_ptr);
    MDB_val mkey;
    unsigned char *key_copy = NULL;

    lmdb_val(&mkey, key, &key_copy, NULL);

    int rc = mdb_del(txn, (MDB_dbi)dbi, &mkey, NULL);
    free(key_copy);
    if (rc == MDB_NOTFOUND) {
        return false;
    } else if (rc != 0) {
        raise_lmdb_error("mdb_del(txn)", rc);
    }
    return true;
}

// Cursor functions

$WORD lmdbQ_libQ__cursor_open($WORD txn_ptr, int64_t dbi) {
    MDB_txn *txn = lmdb_txn(txn_ptr);
    MDB_cursor *cursor;

    int rc = mdb_cursor_open(txn, (MDB_dbi)dbi, &cursor);
    if (rc != 0) {
        raise_lmdb_error("mdb_cursor_open", rc);
    }
    return cursor;
}

B_NoneType lmdbQ_libQ__cursor_close($WORD cursor_ptr) {
    MDB_cursor *cursor = cursor_ptr;
    if (cursor != NULL) {
        mdb_cursor_close(cursor);
    }
    return B_None;
}

B_tuple lmdbQ_libQ__cursor_first($WORD cursor_ptr) {
    MDB_cursor *cursor = lmdb_cursor(cursor_ptr);
    MDB_val key, val;

    int rc = mdb_cursor_get(cursor, &key, &val, MDB_FIRST);
    if (rc == MDB_NOTFOUND) {
        return (B_tuple)B_None;
    } else if (rc != 0) {
        raise_lmdb_error("mdb_cursor_get(first)", rc);
    }

    return $NEWTUPLE(2, actBytesFromCStringLengthCopy(key.mv_data, key.mv_size),
                        actBytesFromCStringLengthCopy(val.mv_data, val.mv_size));
}

B_tuple lmdbQ_libQ__cursor_last($WORD cursor_ptr) {
    MDB_cursor *cursor = lmdb_cursor(cursor_ptr);
    MDB_val key, val;

    int rc = mdb_cursor_get(cursor, &key, &val, MDB_LAST);
    if (rc == MDB_NOTFOUND) {
        return (B_tuple)B_None;
    } else if (rc != 0) {
        raise_lmdb_error("mdb_cursor_get(last)", rc);
    }

    return $NEWTUPLE(2, actBytesFromCStringLengthCopy(key.mv_data, key.mv_size),
                        actBytesFromCStringLengthCopy(val.mv_data, val.mv_size));
}

B_tuple lmdbQ_libQ__cursor_next($WORD cursor_ptr) {
    MDB_cursor *cursor = lmdb_cursor(cursor_ptr);
    MDB_val key, val;

    int rc = mdb_cursor_get(cursor, &key, &val, MDB_NEXT);
    if (rc == MDB_NOTFOUND) {
        return (B_tuple)B_None;
    } else if (rc != 0) {
        raise_lmdb_error("mdb_cursor_get(next)", rc);
    }

    return $NEWTUPLE(2, actBytesFromCStringLengthCopy(key.mv_data, key.mv_size),
                        actBytesFromCStringLengthCopy(val.mv_data, val.mv_size));
}

B_tuple lmdbQ_libQ__cursor_prev($WORD cursor_ptr) {
    MDB_cursor *cursor = lmdb_cursor(cursor_ptr);
    MDB_val key, val;

    int rc = mdb_cursor_get(cursor, &key, &val, MDB_PREV);
    if (rc == MDB_NOTFOUND) {
        return (B_tuple)B_None;
    } else if (rc != 0) {
        raise_lmdb_error("mdb_cursor_get(prev)", rc);
    }

    return $NEWTUPLE(2, actBytesFromCStringLengthCopy(key.mv_data, key.mv_size),
                        actBytesFromCStringLengthCopy(val.mv_data, val.mv_size));
}

B_tuple lmdbQ_libQ__cursor_seek($WORD cursor_ptr, B_bytes seek_key) {
    MDB_cursor *cursor = lmdb_cursor(cursor_ptr);
    MDB_val key, val;

    unsigned char *key_copy = NULL;
    lmdb_val(&key, seek_key, &key_copy, NULL);

    // MDB_SET_RANGE positions at key or next key if not found, and points
    // key at the key in the database
    int rc = mdb_cursor_get(cursor, &key, &val, MDB_SET_RANGE);
    free(key_copy);
    if (rc == MDB_NOTFOUND) {
        return (B_tuple)B_None;
    } else if (rc != 0) {
        raise_lmdb_error("mdb_cursor_get(seek)", rc);
    }

    return $NEWTUPLE(2, actBytesFromCStringLengthCopy(key.mv_data, key.mv_size),
                        actBytesFromCStringLengthCopy(val.mv_data, val.mv_size));
}

B_tuple lmdbQ_libQ__cursor_seek_prefix($WORD cursor_ptr, B_bytes prefix) {
    MDB_cursor *cursor = lmdb_cursor(cursor_ptr);
    MDB_val key, val;

    unsigned char *prefix_copy = NULL;
    lmdb_val(&key, prefix, &prefix_copy, NULL);
    const void *prefix_data = key.mv_data;

    // MDB_SET_RANGE positions at key or next key if not found, and points
    // key at the key in the database
    int rc = mdb_cursor_get(cursor, &key, &val, MDB_SET_RANGE);
    if (rc != 0)
        free(prefix_copy);
    if (rc == MDB_NOTFOUND) {
        return (B_tuple)B_None;
    } else if (rc != 0) {
        raise_lmdb_error("mdb_cursor_get(seek_prefix)", rc);
    }

    // Check if the key starts with the prefix
    bool match = key.mv_size >= (size_t)prefix->nbytes &&
                 memcmp(key.mv_data, prefix_data, (size_t)prefix->nbytes) == 0;
    free(prefix_copy);
    if (match) {
        return $NEWTUPLE(2, actBytesFromCStringLengthCopy(key.mv_data, key.mv_size),
                            actBytesFromCStringLengthCopy(val.mv_data, val.mv_size));
    }

    return (B_tuple)B_None;
}

B_NoneType lmdbQ_libQ__cursor_put($WORD cursor_ptr, B_bytes key, B_bytes value) {
    MDB_cursor *cursor = lmdb_cursor(cursor_ptr);
    MDB_val mkey, mval;
    unsigned char *key_copy = NULL, *value_copy = NULL;

    lmdb_val(&mkey, key, &key_copy, NULL);
    lmdb_val(&mval, value, &value_copy, key_copy);

    int rc = mdb_cursor_put(cursor, &mkey, &mval, 0);
    free(key_copy);
    free(value_copy);
    if (rc != 0) {
        raise_lmdb_error("mdb_cursor_put", rc);
    }
    return B_None;
}

B_NoneType lmdbQ_libQ__cursor_delete($WORD cursor_ptr) {
    MDB_cursor *cursor = lmdb_cursor(cursor_ptr);

    int rc = mdb_cursor_del(cursor, 0);
    if (rc != 0) {
        raise_lmdb_error("mdb_cursor_del", rc);
    }
    return B_None;
}
