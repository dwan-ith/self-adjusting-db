/* From the project root, compile with
 * gcc -std=c11 -O2 -Iengine/include engine/src/zz_fast.c reports/zipzip_sampling_probe.c -o engine/build/sampling_probe.exe
 * All positions use the same frequencies and the same ordered cold stream.
 * The first half warms the tree. Each output row covers the second half.
 */
#include "zz_fast.h"
#include <stdio.h>

enum { N = 65536, HOT = N / 2, HALF = 4 * N };

int main(void) {
    const zzf_mode_t modes[] = {ZZF_ZIPZIP, ZZF_LEARNED};
    puts("mode,hot_position,seed,visits_per_lookup,promotions,demotions");
    for (int m = 0; m < 2; ++m) {
        for (int pos = 0; pos < 8; ++pos) {
            for (int seed = 1; seed <= 10; ++seed) {
                zzf_tree tree;
                zzf_init(&tree, modes[m], N, seed, N);
                for (int k = 0; k < N; ++k)
                    if (!zzf_insert(&tree, k, k, 1.0)) return 1;
                int cold = 0;
                for (int i = 0; i < 2 * HALF; ++i) {
                    int key = HOT;
                    if (i % 8 != pos) {
                        key = cold++ % (N - 1);
                        if (key >= HOT) ++key;
                    }
                    if (i == HALF) tree.st = (zzf_stats){0};
                    uint64_t value;
                    if (!zzf_find(&tree, key, &value) || value != (uint64_t)key) return 2;
                }
                if (!zzf_validate(&tree)) return 3;
                printf("%s,%d,%d,%.8f,%llu,%llu\n", m ? "adaptive" : "static",
                       pos + 1, seed, (double)tree.st.visited / HALF,
                       (unsigned long long)tree.st.restructures,
                       (unsigned long long)tree.st.demotions);
                zzf_destroy(&tree);
            }
        }
    }
    return 0;
}
