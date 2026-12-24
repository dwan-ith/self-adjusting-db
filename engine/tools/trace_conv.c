/* trace_conv — convert key-value cache traces (CSV on stdin) to a compact
 * binary trace on stdout: one record per request,
 *     uint64 key (hash of the anonymized key string), uint8 op (0 get, 1 set, 2 delete)
 *
 *   trace_conv twitter < cluster017 > t017.bin
 *       Twitter twemcache format: timestamp,key,key_size,value_size,client_id,op,ttl
 *   trace_conv meta < kvcache_traces_1.csv > meta1.bin
 *       Meta CacheLib kvcache format: key,op,size,op_count,key_size  (op_count repeats)
 *
 * Other ops (incr, cas, ...) map to set; unknown lines are skipped. The last
 * line of a truncated (range-downloaded) file is dropped if incomplete.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#  include <fcntl.h>
#  include <io.h>
#endif

static uint64_t fnv(const char *s, size_t n) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; i++) { h ^= (uint8_t)s[i]; h *= 1099511628211ull; }
    h ^= h >> 33; h *= 0xFF51AFD7ED558CCDull; h ^= h >> 33;
    return h;
}

static int opcode(const char *s, size_t n) {
    if (n >= 3 && (!strncmp(s, "get", 3) || !strncmp(s, "GET", 3))) return 0;
    if (n >= 6 && (!strncmp(s, "delete", 6) || !strncmp(s, "DELETE", 6))) return 2;
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: trace_conv twitter|meta < in.csv > out.bin\n"); return 1; }
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    int meta = !strcmp(argv[1], "meta");
    static char line[1 << 16];
    unsigned long long in = 0, out = 0;
    while (fgets(line, sizeof line, stdin)) {
        size_t len = strlen(line);
        if (!len || line[len - 1] != '\n') break;          /* truncated tail */
        char *f[8]; size_t fl[8]; int nf = 0;
        char *p = line;
        while (nf < 8) {
            char *c = strchr(p, ',');
            f[nf] = p;
            if (!c) { fl[nf] = strcspn(p, "\r\n"); nf++; break; }
            fl[nf] = (size_t)(c - p); nf++; p = c + 1;
        }
        in++;
        uint64_t key; int op; long rep = 1;
        if (meta) {
            if (nf < 4 || !strncmp(f[0], "key", 3)) continue;
            key = fnv(f[0], fl[0]); op = opcode(f[1], fl[1]); rep = atol(f[3]);
            if (rep < 1) rep = 1;
            if (rep > 1000) rep = 1000;
        } else {
            if (nf < 6) continue;
            key = fnv(f[1], fl[1]); op = opcode(f[5], fl[5]);
        }
        uint8_t rec[9];
        memcpy(rec, &key, 8); rec[8] = (uint8_t)op;
        for (long r = 0; r < rep; r++) { fwrite(rec, 1, 9, stdout); out++; }
    }
    fprintf(stderr, "trace_conv: %llu lines, %llu requests\n", in, out);
    return 0;
}
