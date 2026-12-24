/*
 * trace_conv.c — Convert key-value cache traces (Twitter twemcache / Meta CacheLib)
 * to compact binary traces:
 *
 *   Legacy v1 (9 B/rec):   [u64 key_hash][u8 op]
 *     trace_conv twitter < cluster017 > t017.bin
 *     trace_conv meta    < kvcache_traces_1.csv > meta1.bin
 *
 *   Locality-preserving v2 (17 B/rec, prefixed with 8B magic "TRV20001"):
 *     [u64 key_hash][u64 lex_prefix_be][u8 op]
 *     trace_conv twitter-v2 < cluster017 > t017.tr2
 *     trace_conv meta-v2    < kvcache_traces_1.csv > meta1.tr2
 *
 *   lex_prefix_be packs the first 8 bytes of the raw key string in big-endian
 *   order so sorting keys by (lex_prefix_be, key_hash) preserves native key-space
 *   prefix/spatial locality during trace-native replay.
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

static uint64_t lex_prefix(const char *s, size_t n) {
    uint64_t p = 0;
    size_t m = n < 8 ? n : 8;
    for (size_t i = 0; i < m; i++) p |= ((uint64_t)(uint8_t)s[i]) << (56 - 8 * i);
    return p;
}

static int opcode(const char *s, size_t n) {
    if (n >= 3 && (!strncmp(s, "get", 3) || !strncmp(s, "GET", 3))) return 0;
    if (n >= 6 && (!strncmp(s, "delete", 6) || !strncmp(s, "DELETE", 6))) return 2;
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: trace_conv twitter|meta|twitter-v2|meta-v2 [in.csv [out.bin [max_reqs]]]\n");
        return 1;
    }
    FILE *fin = stdin, *fout = stdout;
    unsigned long long max_reqs = 0;
    if (argc >= 3 && strcmp(argv[2], "-") != 0) {
        fin = fopen(argv[2], "rb");
        if (!fin) { perror(argv[2]); return 1; }
    }
    if (argc >= 4 && strcmp(argv[3], "-") != 0) {
        fout = fopen(argv[3], "wb");
        if (!fout) { perror(argv[3]); return 1; }
    }
    if (argc >= 5) max_reqs = strtoull(argv[4], NULL, 10);
#ifdef _WIN32
    if (fout == stdout) _setmode(_fileno(stdout), _O_BINARY);
#endif
    int meta = !strncmp(argv[1], "meta", 4);
    int v2   = (strstr(argv[1], "-v2") != NULL);
    if (v2) fwrite("TRV20001", 1, 8, fout);

    static char line[1 << 16];
    unsigned long long in = 0, out = 0;
    while (fgets(line, sizeof line, fin)) {
        if (max_reqs && out >= max_reqs) break;
        size_t len = strlen(line);
        if (!len) break;
        char *f[8]; size_t fl[8]; int nf = 0;
        char *p = line;
        while (nf < 8) {
            char *c = strchr(p, ',');
            f[nf] = p;
            if (!c) { fl[nf] = strcspn(p, "\r\n"); nf++; break; }
            fl[nf] = (size_t)(c - p); nf++; p = c + 1;
        }
        in++;
        uint64_t key, lex; int op; long rep = 1;
        if (meta) {
            if (nf < 4 || !strncmp(f[0], "key", 3)) continue;
            key = fnv(f[0], fl[0]); lex = lex_prefix(f[0], fl[0]);
            op = opcode(f[1], fl[1]); rep = atol(f[3]);
            if (rep < 1) rep = 1;
            if (rep > 1000) rep = 1000;
        } else {
            if (nf < 6) continue;
            key = fnv(f[1], fl[1]); lex = lex_prefix(f[1], fl[1]);
            op = opcode(f[5], fl[5]);
        }
        if (v2) {
            uint8_t rec[17];
            memcpy(rec, &key, 8); memcpy(rec + 8, &lex, 8); rec[16] = (uint8_t)op;
            for (long r = 0; r < rep && (!max_reqs || out < max_reqs); r++) { fwrite(rec, 1, 17, fout); out++; }
        } else {
            uint8_t rec[9];
            memcpy(rec, &key, 8); rec[8] = (uint8_t)op;
            for (long r = 0; r < rep && (!max_reqs || out < max_reqs); r++) { fwrite(rec, 1, 9, fout); out++; }
        }
    }
    if (fin != stdin) fclose(fin);
    if (fout != stdout) fclose(fout);
    fprintf(stderr, "trace_conv (%s): %llu lines, %llu requests\n", v2 ? "v2" : "v1", in, out);
    return 0;
}
