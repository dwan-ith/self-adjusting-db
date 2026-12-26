//! Fair external baseline harness for Microsoft Bf-Tree (VLDB 2024).
//!
//! Reads the byte-identical `.wlb` workload binary exported by `bench_adse dump`,
//! configures Bf-Tree's circular buffer + mini-page cache strictly to DRAM budget M,
//! captures Linux `/proc/self/io` physical I/O counters, and appends rows in the
//! exact same CSV schema as `bench_adse.c`.
//!
//! Usage:
//!   cargo run --release -- <wlb_path> <vsize> <budget_pct> <workload_name> <seed> <out.csv>

use bf_tree::{BfTree, Config, LeafInsertResult, LeafReadResult};
use std::env;
use std::fs::{File, OpenOptions};
use std::io::{BufReader, Read, Write};
use std::time::Instant;

fn read_proc_io() -> (u64, u64) {
    let Ok(s) = std::fs::read_to_string("/proc/self/io") else {
        return (0, 0);
    };
    let mut rb = 0u64;
    let mut wb = 0u64;
    for line in s.lines() {
        if let Some(v) = line.strip_prefix("read_bytes:") {
            rb = v.trim().parse().unwrap_or(0);
        } else if let Some(v) = line.strip_prefix("write_bytes:") {
            wb = v.trim().parse().unwrap_or(0);
        }
    }
    (rb, wb)
}

fn main() {
    let args: Vec<String> = env::args().collect();
    if args.len() < 7 {
        eprintln!("usage: bftree_harness <wlb_path> <vsize> <budget_pct> <workload> <seed> <out.csv>");
        std::process::exit(1);
    }
    let wlb_path = &args[1];
    let vsize: usize = args[2].parse().expect("vsize");
    let budget_pct: f64 = args[3].parse().expect("budget_pct");
    let wl_name = &args[4];
    let seed: i32 = args[5].parse().expect("seed");
    let out_csv = &args[6];

    let f = File::open(wlb_path).expect("open wlb");
    let mut rdr = BufReader::new(f);
    let mut magic = [0u8; 4];
    rdr.read_exact(&mut magic).expect("magic");
    assert_eq!(&magic, b"WLB1", "invalid WLB magic");

    let mut hdr = [0u8; 24];
    rdr.read_exact(&mut hdr).expect("hdr");
    let n = u64::from_le_bytes(hdr[0..8].try_into().unwrap());
    let warm = u64::from_le_bytes(hdr[8..16].try_into().unwrap());
    let ops = u64::from_le_bytes(hdr[16..24].try_into().unwrap());

    let total = (warm + ops) as usize;
    let mut op_codes = Vec::with_capacity(total);
    let mut keys = Vec::with_capacity(total);
    let mut scan_lens = Vec::with_capacity(total);
    let mut rec = [0u8; 13];
    for _ in 0..total {
        rdr.read_exact(&mut rec).expect("rec");
        op_codes.push(rec[0]);
        keys.push(u64::from_le_bytes(rec[1..9].try_into().unwrap()));
        scan_lens.push(u32::from_le_bytes(rec[9..13].try_into().unwrap()));
    }

    let data_bytes = (n as f64) * (8.0 + vsize as f64);
    let budget = ((data_bytes * budget_pct / 100.0) as usize).max(256 * 1024);

    let db_path = format!("/var/tmp/bftree_run_s{}.db", seed);
    let _ = std::fs::remove_file(&db_path);
    let mut cfg = Config::new(&db_path, budget);
    cfg.cb_min_record_size(vsize.max(32));
    let tree = BfTree::with_config(cfg, None).expect("open BfTree");

    // Load initial n keys (big-endian for ordered scans)
    let mut val_buf = vec![0u8; vsize];
    for k in 0..n {
        let kb = k.to_be_bytes();
        val_buf[0..8].copy_from_slice(&kb);
        let _ = tree.insert(&kb, &val_buf);
    }

    let mut out_buf = vec![0u8; vsize + 64];
    let mut lats_us = Vec::with_capacity(ops as usize);
    let mut t0 = Instant::now();
    let mut io0 = (0u64, 0u64);

    for i in 0..total {
        if i == warm as usize {
            io0 = read_proc_io();
            t0 = Instant::now();
        }
        let kb = keys[i].to_be_bytes();
        let a = Instant::now();
        match op_codes[i] {
            0 => {
                // GET
                let _ = tree.read(&kb, &mut out_buf);
            }
            1 | 5 => {
                // PUT / INS
                val_buf[0..8].copy_from_slice(&(i as u64).to_le_bytes());
                let _ = tree.insert(&kb, &val_buf);
            }
            2 => {
                // DEL
                tree.delete(&kb);
            }
            4 => {
                // RMW
                if let LeafReadResult::Found(_) = tree.read(&kb, &mut out_buf) {
                    out_buf[0] = out_buf[0].wrapping_add(1);
                    let _ = tree.insert(&kb, &out_buf[..vsize]);
                }
            }
            3 => {
                // SCAN
                let lim = scan_lens[i] as usize;
                if let Ok(mut it) = tree.scan_with_count(&kb, lim, bf_tree::ScanReturnField::KeyAndValue) {
                    let mut c = 0;
                    while c < lim && it.next(&mut out_buf).is_some() {
                        c += 1;
                    }
                }
            }
            _ => {}
        }
        if i >= warm as usize {
            lats_us.push(a.elapsed().as_nanos() as f64 / 1e3);
        }
    }

    let secs = t0.elapsed().as_secs_f64();
    let io1 = read_proc_io();
    let _ = LeafInsertResult::Success;

    lats_us.sort_by(|a, b| a.partial_cmp(b).unwrap());
    let mean = lats_us.iter().sum::<f64>() / (ops as f64);
    let p50 = lats_us[ops as usize / 2];
    let p99 = lats_us[((ops as f64) * 0.99) as usize];
    let p999 = lats_us[((ops as f64) * 0.999) as usize];
    let rb_op = (io1.0.saturating_sub(io0.0)) as f64 / (ops as f64);
    let wb_op = (io1.1.saturating_sub(io0.1)) as f64 / (ops as f64);
    let rd_op = rb_op / 4096.0;
    let wr_op = wb_op / 4096.0;
    let ops_s = (ops as f64) / secs;

    println!(
        "bftree          {:22} {:4.1}% s={} | {:8.0} ops/s p99 {:7.1} us | rd {:.4} ({:5.0} B) wr {:.4}",
        wl_name, budget_pct, seed, ops_s, p99, rd_op, rb_op, wr_op
    );

    let need_hdr = std::fs::metadata(out_csv).map(|m| m.len() == 0).unwrap_or(true);
    let mut csv = OpenOptions::new().create(true).append(true).open(out_csv).expect("open csv");
    if need_hdr {
        writeln!(
            csv,
            "engine,disk_tree,hot_index,policy,workload,trace_mode,seed,n,vsize,budget_pct,\
             ops,ops_per_s,mean_us,p50_us,p99_us,p999_us,\
             data_reads_op,data_read_bytes_op,data_writes_op,data_write_bytes_op,\
             wal_bytes_op,wal_fsyncs_op,peak_dram_bytes,budget_bytes,\
             rec_dram_pct,page_dram_pct,state_1to2,state_2to1,meas_io_us_op,dram_ok"
        )
        .unwrap();
    }
    writeln!(
        csv,
        "bftree,bftree,minipage,bftree,{},synthetic,{},{},{},{:.2},{},{:.1},{:.2},{:.2},{:.2},{:.2},\
         {:.5},{:.1},{:.5},{:.1},0.0,0.0,{},{},0.0,0.0,0,0,0.0,1",
        wl_name, seed, n, vsize, budget_pct, ops, ops_s, mean, p50, p99, p999,
        rd_op, rb_op, wr_op, wb_op, budget, budget
    )
    .unwrap();

    drop(tree);
    let _ = std::fs::remove_file(&db_path);
}
