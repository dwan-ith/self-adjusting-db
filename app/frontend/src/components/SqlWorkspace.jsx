import React, { useState } from 'react'
import {
  AlertTriangle,
  CheckCircle2,
  ChevronRight,
  Clock,
  Eraser,
  FileSearch,
  Play,
  RefreshCw,
  Table2,
} from 'lucide-react'
import { BufferPoolVisualizer } from './BufferPoolVisualizer'

const SAMPLE_QUERIES = [
  {
    label: 'Point Lookup (1 page — Miss then Hit)',
    sql: 'SELECT id, name, branch, cgpa FROM students WHERE id = 42;',
  },
  {
    label: 'Filter + Sort (Full Table Scan)',
    sql: "SELECT id, name, branch, year, cgpa FROM students WHERE branch = 'CSE' AND cgpa >= 9.0 ORDER BY cgpa DESC LIMIT 20;",
  },
  {
    label: 'Aggregate Scan (COUNT / AVG / MAX)',
    sql: 'SELECT COUNT(*), AVG(cgpa), MIN(cgpa), MAX(cgpa) FROM students;',
  },
  {
    label: 'Update Row (Marks Frame DIRTY)',
    sql: 'UPDATE students SET cgpa = 9.85 WHERE id = 42;',
  },
  {
    label: 'Large Scan (Cycles Buffer Pool)',
    sql: 'SELECT COUNT(*) FROM enrollments;',
  },
  {
    label: 'Explain Plan (No Pages Touched)',
    sql: 'EXPLAIN SELECT * FROM students WHERE id = 42;',
  },
  {
    label: 'Create Custom Table',
    sql: 'CREATE TABLE IF NOT EXISTS demo_notes (id INT PRIMARY KEY, title TEXT, score REAL);',
  },
  {
    label: 'Insert Into Custom Table',
    sql: "INSERT INTO demo_notes VALUES (1, 'Zip-Zip Tree', 9.9), (2, 'RL Hedge', 9.8);",
  },
]

export function SqlWorkspace({
  sql,
  setSql,
  onRunQuery,
  queryStatus,
  queryResult,
  queryError,
  schema,
  onRefreshSchema,
  pool,
  events,
  frameHighlights,
  onFlush,
  onReplay,
  replaySpeed,
  setReplaySpeed,
  isReplaying,
}) {
  const [expandedTables, setExpandedTables] = useState({ students: true })
  const [showExplorer, setShowExplorer] = useState(true)

  const handleKeyDown = (e) => {
    if ((e.ctrlKey || e.metaKey) && e.key === 'Enter') {
      e.preventDefault()
      onRunQuery(sql)
    }
  }

  return (
    <div className="flex flex-col gap-5">
      {/* Compact Editorial Intro Strip */}
      <div className="flex flex-wrap items-end justify-between gap-4 pb-4 border-b border-rule">
        <div>
          <div className="font-mono text-[10px] uppercase tracking-[0.18em] text-eyebrow mb-1">
            01 / SQL Workspace
          </div>
          <h2 className="font-serif text-3xl sm:text-4xl font-bold tracking-tight text-ink leading-tight">
            Query pages through the{' '}
            <span className="italic text-accent">buffer pool.</span>
          </h2>
        </div>

        <button
          onClick={() => setShowExplorer((v) => !v)}
          className="font-mono text-[11px] uppercase tracking-[0.14em] text-muted hover:text-accent border-b border-rule hover:border-accent pb-0.5 transition"
        >
          {showExplorer ? 'Hide Schema Explorer' : 'Show Schema Explorer'}
        </button>
      </div>

      {/* Main Split Workspace */}
      <div className="grid grid-cols-1 xl:grid-cols-12 gap-6 items-start">
        {/* Optional Collapsible Schema Explorer */}
        {showExplorer && (
          <div className="xl:col-span-2 bg-surface border border-rule p-3.5">
            <div className="flex items-center justify-between pb-2 mb-2.5 border-b border-rule">
              <span className="font-mono text-[10px] uppercase tracking-[0.14em] text-eyebrow font-semibold">
                Schema
              </span>
              <button
                onClick={onRefreshSchema}
                className="text-eyebrow hover:text-accent transition"
                title="Refresh schema"
              >
                <RefreshCw className="w-3 h-3" />
              </button>
            </div>

            <div className="space-y-2">
              {(schema.tables || []).map((t) => {
                const open = !!expandedTables[t.name]
                return (
                  <div key={t.name} className="border-b border-rule/60 pb-2 last:border-b-0">
                    <button
                      onClick={() =>
                        setExpandedTables((prev) => ({
                          ...prev,
                          [t.name]: !prev[t.name],
                        }))
                      }
                      className="w-full flex items-center justify-between text-xs py-1 text-ink hover:text-accent transition"
                    >
                      <span className="flex items-center gap-1.5 font-semibold">
                        <ChevronRight
                          className={`w-3.5 h-3.5 text-eyebrow transition-transform ${
                            open ? 'rotate-90' : ''
                          }`}
                        />
                        <Table2 className="w-3.5 h-3.5 text-accent" />
                        {t.name}
                      </span>
                      <span className="font-mono text-[10px] text-eyebrow">
                        {t.num_pages}p
                      </span>
                    </button>

                    {open && (
                      <div className="pl-4 pt-1 space-y-1">
                        <div className="flex items-center justify-between text-[10px] font-mono text-eyebrow pb-1">
                          <span>{t.row_count} rows</span>
                          <button
                            onClick={() => setSql(`SELECT * FROM ${t.name} LIMIT 20;`)}
                            className="text-accent hover:underline font-medium"
                          >
                            SELECT ↗
                          </button>
                        </div>
                        {t.columns.map((c) => (
                          <div
                            key={c.name}
                            className="flex items-center justify-between text-[11px] font-mono text-muted"
                          >
                            <span>
                              {c.name}
                              {c.primary_key && (
                                <span className="ml-1 text-[9px] text-accent font-semibold">
                                  PK
                                </span>
                              )}
                            </span>
                            <span className="text-[10px] text-eyebrow">{c.type}</span>
                          </div>
                        ))}
                      </div>
                    )}
                  </div>
                )
              })}
            </div>

            <div className="mt-3 pt-2.5 border-t border-rule font-mono text-[10px] text-eyebrow">
              Page size: {schema.page_size_bytes} B
            </div>
          </div>
        )}

        {/* Center: SQL Editor + Output */}
        <div
          className={`${
            showExplorer ? 'xl:col-span-5' : 'xl:col-span-6'
          } flex flex-col gap-4 min-w-0`}
        >
          {/* SQL Editor Card */}
          <div className="bg-surface border border-rule overflow-hidden">
            <div className="flex flex-wrap items-center justify-between gap-2 px-4 py-2.5 border-b border-rule bg-paper/60">
              <div className="flex items-center gap-2">
                <span className="font-mono text-[10px] uppercase tracking-[0.14em] text-ink font-semibold">
                  SQL Command
                </span>
                <span className="font-mono text-[10px] text-eyebrow">
                  · Ctrl+Enter
                </span>
              </div>

              <select
                value=""
                onChange={(e) => {
                  if (e.target.value) setSql(e.target.value)
                }}
                className="font-mono text-[11px] bg-surface border border-rule px-2.5 py-1 text-ink max-w-[240px] focus:outline-none focus:border-accent"
              >
                <option value="">Load sample query…</option>
                {SAMPLE_QUERIES.map((q) => (
                  <option key={q.label} value={q.sql}>
                    {q.label}
                  </option>
                ))}
              </select>
            </div>

            {/* Deep editorial navy ink surface for crisp SQL readability */}
            <textarea
              value={sql}
              onChange={(e) => setSql(e.target.value)}
              onKeyDown={handleKeyDown}
              rows={5}
              spellCheck={false}
              placeholder="SELECT * FROM students WHERE id = 42;"
              className="w-full bg-ink text-paper font-mono text-sm p-4 focus:outline-none resize-y min-h-[120px] leading-relaxed placeholder:text-paper/40"
            />

            <div className="flex flex-wrap items-center justify-between gap-2 px-4 py-2.5 border-t border-rule bg-surface">
              <div className="flex items-center gap-2">
                <button
                  onClick={() => onRunQuery(sql)}
                  disabled={queryStatus === 'running' || !sql.trim()}
                  className="flex items-center gap-1.5 px-4 py-1.5 bg-accent hover:bg-accent/90 text-paper font-mono text-[11px] uppercase tracking-wider font-semibold transition disabled:opacity-50"
                >
                  <Play className="w-3 h-3 fill-current" />
                  {queryStatus === 'running' ? 'Running…' : 'Run Query'}
                </button>

                <button
                  onClick={() => {
                    const trimmed = sql.trim()
                    if (!trimmed) return
                    const expSql = trimmed.toUpperCase().startsWith('EXPLAIN')
                      ? trimmed
                      : `EXPLAIN ${trimmed}`
                    onRunQuery(expSql)
                  }}
                  disabled={queryStatus === 'running' || !sql.trim()}
                  className="flex items-center gap-1 px-3 py-1.5 bg-surface hover:bg-subtle border border-rule text-ink font-mono text-[11px] uppercase tracking-wider transition disabled:opacity-50"
                >
                  <FileSearch className="w-3.5 h-3.5" />
                  Explain
                </button>

                <button
                  onClick={() => setSql('')}
                  className="flex items-center gap-1 px-2.5 py-1.5 text-muted hover:text-accent font-mono text-[11px] uppercase tracking-wider transition"
                >
                  <Eraser className="w-3.5 h-3.5" />
                  Clear
                </button>
              </div>

              <div className="font-mono text-[11px]">
                {queryStatus === 'success' && queryResult && (
                  <span className="flex items-center gap-1 text-sage font-medium">
                    <CheckCircle2 className="w-3.5 h-3.5" />
                    {queryResult.elapsed_ms} ms · {queryResult.row_count} row(s)
                  </span>
                )}
                {queryStatus === 'error' && (
                  <span className="flex items-center gap-1 text-accent font-medium">
                    <AlertTriangle className="w-3.5 h-3.5" />
                    Error
                  </span>
                )}
                {queryStatus === 'idle' && (
                  <span className="flex items-center gap-1 text-eyebrow">
                    <Clock className="w-3.5 h-3.5" />
                    Ready
                  </span>
                )}
              </div>
            </div>
          </div>

          {/* Per-Query Buffer Pool I/O Strip */}
          {queryResult?.page_stats && (
            <div className="flex flex-wrap items-center gap-2 bg-surface border border-rule px-3.5 py-2.5 text-[11px] font-mono">
              <span className="text-[10px] uppercase tracking-[0.14em] text-eyebrow mr-1">
                Query I/O
              </span>
              <IOBadge label="Plan" val={queryResult.plan} cls="bg-subtle text-ink" />
              <IOBadge
                label="Pages"
                val={queryResult.page_stats.pages_touched}
                cls="bg-navyLight text-ink"
              />
              <IOBadge
                label="Hits"
                val={queryResult.page_stats.hits}
                cls="bg-sageLight text-sage"
              />
              <IOBadge
                label="Misses"
                val={queryResult.page_stats.misses}
                cls="bg-ochreLight text-ochre"
              />
              <IOBadge
                label="Evictions"
                val={queryResult.page_stats.evictions}
                cls="bg-accentLight text-accent"
              />
              {queryResult.page_stats.bypasses > 0 && (
                <IOBadge
                  label="Bypasses"
                  val={queryResult.page_stats.bypasses}
                  cls="bg-accentLight text-accent"
                />
              )}
            </div>
          )}

          {/* Error Panel */}
          {queryError && (
            <div className="bg-accentLight border border-accent/40 p-4 text-sm text-accent">
              <div className="flex items-center gap-2 font-mono text-xs uppercase tracking-wider font-semibold mb-1">
                <AlertTriangle className="w-4 h-4" />
                <span>
                  {queryError.errorType === 'unsupported_sql'
                    ? 'Unsupported SQL Feature'
                    : queryError.errorType === 'syntax_error'
                    ? 'SQL Syntax Error'
                    : 'Execution Error'}
                </span>
              </div>
              <p className="font-mono text-xs text-ink">{queryError.message}</p>
            </div>
          )}

          {/* Tabular Results Panel */}
          <div className="bg-surface border border-rule overflow-hidden flex flex-col min-h-[250px]">
            <div className="flex items-center justify-between px-4 py-2.5 border-b border-rule bg-paper/60">
              <span className="font-mono text-[10px] uppercase tracking-[0.14em] text-ink font-semibold">
                Query Output
              </span>
              {queryResult?.message && (
                <span className="font-mono text-[11px] text-muted">
                  {queryResult.message}
                </span>
              )}
            </div>

            <div className="flex-1 overflow-auto max-h-[360px]">
              {!queryResult ? (
                <div className="p-10 text-center text-eyebrow text-xs">
                  Execute a SQL statement above to inspect tabular results and watch real page accesses unfold.
                </div>
              ) : queryResult.columns?.length > 0 ? (
                <table className="w-full text-left border-collapse font-mono text-xs">
                  <thead className="sticky top-0 bg-paper border-b border-rule text-ink">
                    <tr>
                      {queryResult.columns.map((col, idx) => (
                        <th
                          key={`${col}-${idx}`}
                          className="px-3.5 py-2 text-[10px] uppercase tracking-wider font-semibold whitespace-nowrap"
                        >
                          {col}
                        </th>
                      ))}
                    </tr>
                  </thead>
                  <tbody className="divide-y divide-rule/70">
                    {queryResult.rows.length === 0 ? (
                      <tr>
                        <td
                          colSpan={queryResult.columns.length}
                          className="px-4 py-8 text-center text-eyebrow"
                        >
                          0 rows returned
                        </td>
                      </tr>
                    ) : (
                      queryResult.rows.map((row, rIdx) => (
                        <tr key={rIdx} className="hover:bg-paper/70 transition-colors">
                          {row.map((cell, cIdx) => (
                            <td
                              key={cIdx}
                              className="px-3.5 py-2 text-ink whitespace-nowrap"
                            >
                              {cell === null || cell === undefined ? (
                                <span className="text-eyebrow italic">NULL</span>
                              ) : (
                                String(cell)
                              )}
                            </td>
                          ))}
                        </tr>
                      ))
                    )}
                  </tbody>
                </table>
              ) : null}
            </div>
          </div>
        </div>

        {/* Right: Synchronized Live Buffer Pool Visualizer */}
        <div className={`${showExplorer ? 'xl:col-span-5' : 'xl:col-span-6'} min-w-0`}>
          <BufferPoolVisualizer
            pool={pool}
            events={events}
            frameHighlights={frameHighlights}
            onFlush={onFlush}
            onReplay={onReplay}
            replaySpeed={replaySpeed}
            setReplaySpeed={setReplaySpeed}
            isReplaying={isReplaying}
            compact
          />
        </div>
      </div>
    </div>
  )
}

function IOBadge({ label, val, cls }) {
  return (
    <span className={`px-2 py-0.5 ${cls}`}>
      <span className="opacity-70">{label}: </span>
      <span className="font-semibold">{val}</span>
    </span>
  )
}
