cmake_minimum_required(VERSION 3.16)
project(adse_engine C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

option(ADSE_ASAN "Enable AddressSanitizer + UBSan" OFF)
option(ADSE_TSAN "Enable ThreadSanitizer (Linux)" OFF)

add_compile_options(-Wall -Wextra)
if(NOT WIN32)
    add_compile_definitions(_GNU_SOURCE)
endif()

if(ADSE_ASAN)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address,undefined)
elseif(ADSE_TSAN)
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=thread)
else()
    add_compile_options(-O2 -march=native)
endif()

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)
find_package(Threads REQUIRED)

set(MATH_LIB "")
if(NOT WIN32)
    set(MATH_LIB m)
endif()

# Core libraries
add_library(engine_mem STATIC src/zipzip.c src/splay.c src/btree.c src/bzz.c src/zz_fast.c src/art.c)
add_library(engine_disk STATIC
    src/nstore.c src/wal.c src/dbt.c src/szz.c src/szx.c src/sha256.c src/cbt.c src/cdb.c src/zzt.c
    src/disk_tree.c src/hot_hash.c src/hot_perleaf.c src/hot_btree.c src/hot_treap.c
    src/hot_zz.c src/hot_zz_aug.c src/hot_index.c src/freq_est.c src/cost_ctrl.c src/minisim.c src/ghost.c
    src/adse.c src/adse_mt.c)
target_link_libraries(engine_disk PUBLIC engine_mem Threads::Threads ${MATH_LIB})

# Tests
foreach(t test_zipzip test_zz_fast_art test_nstore test_dbt test_szz test_szx test_cdb test_canonical test_crash test_crash_szx test_zzt test_adse test_hotindex test_adse_mt)
    add_executable(${t} tests/${t}.c)
    target_link_libraries(${t} PRIVATE engine_disk engine_mem Threads::Threads ${MATH_LIB})
endforeach()
# test_cbt white-box includes ../src/cbt.c directly
add_executable(test_cbt tests/test_cbt.c src/nstore.c src/wal.c src/sha256.c)
target_link_libraries(test_cbt PRIVATE ${MATH_LIB})

# Tools
add_executable(trace_conv tools/trace_conv.c)
add_executable(oracle_solver tools/oracle_solver.c)
target_link_libraries(oracle_solver PRIVATE ${MATH_LIB})

# Benchmarks
foreach(b bench_lookup sim_tier bench_real bench_real_trackA bench_cdb bench_trackA bench_sync bench_adse bench_hotindex)
    add_executable(${b} bench/${b}.c)
    target_link_libraries(${b} PRIVATE engine_disk engine_mem ${MATH_LIB})
endforeach()

foreach(bm bench_concurrent bench_concurrent_trackA bench_adse_mt)
    add_executable(${bm} bench/${bm}.c)
    target_link_libraries(${bm} PRIVATE engine_disk engine_mem Threads::Threads ${MATH_LIB})
endforeach()

enable_testing()
foreach(t test_zipzip test_zz_fast_art test_nstore test_dbt test_szz test_szx test_cbt test_cdb test_canonical test_crash test_crash_szx test_zzt test_adse test_hotindex test_adse_mt)
    add_test(NAME ${t} COMMAND ${t})
endforeach()
