import React from 'react'

export function AboutPanel() {
  return (
    <div className="max-w-5xl mx-auto flex flex-col gap-10 py-2">
      {/* Editorial Hero matching reference aesthetic */}
      <section className="pb-8 border-b border-rule">
        <div className="font-mono text-[10px] uppercase tracking-[0.18em] text-eyebrow mb-3">
          DBMS Research · 2026
        </div>
        <h2 className="font-serif text-4xl sm:text-5xl font-bold tracking-tight text-ink leading-[1.1] max-w-3xl">
          Thinking carefully about{' '}
          <span className="italic text-accent">buffer caching.</span>
        </h2>
        <div className="mt-6 pt-5 border-t border-rule grid grid-cols-1 md:grid-cols-12 gap-6 items-start">
          <p className="md:col-span-6 text-sm text-muted leading-relaxed">
            A self-adjusting DBMS buffer cache built on iterative Zip-Zip Trees
            and Full-Information Ghost-Regret Reinforcement Learning — paired
            with a genuine page-based SQL engine so every query hit, miss, and
            eviction you observe is real.
          </p>
          <div className="md:col-span-6 p-3.5 bg-surface border border-rule font-mono text-xs text-ink leading-relaxed">
            SQL Query → MiniDB Parser & Planner → Page Fetch(table_id, page_no)
            → BufferPoolManager → Policy (Zip-Zip+RL / ARC / LRU-K / W-TinyLFU)
            → FileDisk (1 KB pages)
          </div>
        </div>
      </section>

      {/* Editorial 01 / Architecture two-column section */}
      <section className="grid grid-cols-1 md:grid-cols-12 gap-8 pb-8 border-b border-rule">
        <div className="md:col-span-5">
          <div className="font-mono text-[10px] uppercase tracking-[0.18em] text-eyebrow mb-2">
            01 / Honest Integration
          </div>
          <h3 className="font-serif text-3xl font-bold text-ink leading-tight">
            Real pages on disk,{' '}
            <span className="italic text-accent">zero</span> simulated hits.
          </h3>
        </div>
        <div className="md:col-span-7 space-y-3 text-sm text-muted leading-relaxed">
          <p>
            SQL queries entered in the SQL Workspace are <strong>not</strong>{' '}
            executed against SQLite. They are parsed and executed by{' '}
            <code className="font-mono text-xs text-accent">app/minidb/</code>{' '}
            over fixed 1 KB binary heap files (
            <code className="font-mono text-xs text-ink">data/minidb/*.tbl</code>
            ), routing every page read and write through our{' '}
            <code className="font-mono text-xs text-ink">BufferPoolManager</code>.
          </p>
          <p>
            SQLite (<code className="font-mono text-xs text-ink">benchmark.db</code>,
            3NF schema with <code className="font-mono text-xs text-ink">V_RUN_SUMMARY</code>)
            is used strictly to store and query historical benchmark results.
          </p>
        </div>
      </section>

      {/* Two editorial cards: SQL Subset & RL Algorithm */}
      <section className="grid grid-cols-1 md:grid-cols-2 gap-6">
        <div className="bg-surface border border-rule p-6">
          <div className="font-mono text-[10px] uppercase tracking-[0.16em] text-eyebrow mb-2">
            02 / Supported SQL Subset
          </div>
          <h4 className="font-serif text-xl font-bold text-ink mb-3">
            MiniDB Query Language
          </h4>
          <ul className="text-xs text-muted space-y-2 list-disc list-inside leading-relaxed">
            <li>
              <code className="font-mono text-ink">CREATE TABLE</code> /{' '}
              <code className="font-mono text-ink">DROP TABLE</code> (INT, REAL, TEXT, BOOL, PRIMARY KEY)
            </li>
            <li>
              <code className="font-mono text-ink">INSERT INTO ... VALUES (...), (...)</code>
            </li>
            <li>
              <code className="font-mono text-ink">SELECT</code> with{' '}
              <code className="font-mono text-ink">WHERE</code> (=, !=, &lt;, &lt;=, &gt;, &gt;=, AND, OR, NOT, BETWEEN, LIKE)
            </li>
            <li>
              <code className="font-mono text-ink">ORDER BY</code> (ASC / DESC) and{' '}
              <code className="font-mono text-ink">LIMIT</code>
            </li>
            <li>
              Aggregates: <code className="font-mono text-ink">COUNT(*)</code>,{' '}
              <code className="font-mono text-ink">COUNT</code>,{' '}
              <code className="font-mono text-ink">SUM</code>,{' '}
              <code className="font-mono text-ink">AVG</code>,{' '}
              <code className="font-mono text-ink">MIN</code>,{' '}
              <code className="font-mono text-ink">MAX</code>
            </li>
            <li>
              <code className="font-mono text-ink">UPDATE</code> &{' '}
              <code className="font-mono text-ink">DELETE</code> (marks frames DIRTY; Flush writes back)
            </li>
            <li>
              <code className="font-mono text-ink">EXPLAIN &lt;query&gt;</code>
            </li>
          </ul>
          <p className="mt-4 pt-3 border-t border-rule text-xs text-accent">
            <strong>Limitations:</strong> Single-table queries only. JOIN, GROUP BY,
            subqueries, and transactions are rejected with an explicit error.
          </p>
        </div>

        <div className="bg-surface border border-rule p-6">
          <div className="font-mono text-[10px] uppercase tracking-[0.16em] text-eyebrow mb-2">
            03 / Core Algorithm
          </div>
          <h4 className="font-serif text-xl font-bold text-ink mb-3">
            Zip-Zip Tree + Ghost-Regret RL
          </h4>
          <ul className="text-xs text-muted space-y-2 list-disc list-inside leading-relaxed">
            <li>
              <strong className="text-ink">O(log n) Eviction Index:</strong> Iterative
              Tarjan–Levy–Timmel Zip-Zip Tree keyed by bit-packed page utility.
            </li>
            <li>
              <strong className="text-ink">Full-Information Hedge:</strong> Evaluates
              both the chosen expert's real ghost evictions (miss regret) and
              the non-chosen expert's counterfactual candidates (hit regret).
            </li>
            <li>
              <strong className="text-ink">RL-Gated Admission Filter:</strong> 4-row
              Count-Min Sketch rejects cold one-hit wonders and scan pollution
              when frequency dominates, and opens automatically on phase shifts.
            </li>
            <li>
              <strong className="text-ink">5-Seed Verified #1:</strong> Leads overall
              6-workload average hit rate (37.72%) and changing-hotspot adaptability
              (47.38% ± 0.24%).
            </li>
          </ul>
        </div>
      </section>
    </div>
  )
}
