/*
 * wal.h — logical redo log (put / delete) with group commit.
 *
 * Record: [u32 len][u32 crc][u64 lsn][u8 op][u64 key][payload]. A commit
 * writes the buffered records and forces them to stable storage. Replay
 * stops at the first record with a bad checksum (a torn tail), so a crash
 * loses at most the uncommitted suffix. After a checkpoint the log is
 * truncated; records with lsn <= the checkpoint's lsn are skipped anyway,
 * so a crash between checkpoint and truncation is harmless.
 */
#ifndef WAL_H
#define WAL_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

enum { WAL_PUT = 1, WAL_DEL = 2 };

typedef struct wal wal;
typedef void (*wal_apply_fn)(void *ctx, int op, uint64_t key, const void *payload, uint32_t len);

wal     *wal_open(const char *path, bool create);
void     wal_close(wal *w);
uint64_t wal_append(wal *w, int op, uint64_t key, const void *payload, uint32_t len); /* returns lsn */
void     wal_commit(wal *w);                 /* durable up to the last append */
/* Replay records with lsn > after_lsn; returns the number applied and sets
 * the next lsn so new appends continue the sequence.                      */
size_t   wal_replay(wal *w, uint64_t after_lsn, wal_apply_fn fn, void *ctx);
void     wal_truncate(wal *w);               /* after a durable checkpoint  */
uint64_t wal_lsn(const wal *w);              /* last assigned lsn           */
uint64_t wal_commits(const wal *w);
uint64_t wal_bytes(const wal *w);
uint64_t wal_appends(const wal *w);
uint64_t wal_sync_ns(const wal *w);
void     wal_reset_stats(wal *w);

#endif
