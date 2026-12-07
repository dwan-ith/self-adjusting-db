import React, { useState } from 'react'
import { HardDrive, Layers, Play, Sparkles, Zap } from 'lucide-react'

const TABLE_STYLES = {
  students: 'border-ink/25 bg-navyLight text-ink',
  courses: 'border-accent/35 bg-accentLight text-accent',
  enrollments: 'border-sage/35 bg-sageLight text-sage',
}

const EVENT_BADGE = {
  HIT: 'bg-sageLight text-sage border-sage/30',
  MISS: 'bg-ochreLight text-ochre border-ochre/30',
  LOAD: 'bg-navyLight text-ink border-ink/25',
  EVICT: 'bg-accentLight text-accent border-accent/35',
  WRITEBACK: 'bg-subtle text-ink border-ink/30',
  DIRTY: 'bg-ochreLight text-ochre border-ochre/40',
  BYPASS: 'bg-accentLight text-accent border-accent/30',
}

export function BufferPoolVisualizer({
  pool,
  events,
  frameHighlights,
  onFlush,
  onReplay,
  replaySpeed,
  setReplaySpeed,
  isReplaying,
  compact = false,
}) {
  const [filterType, setFilterType] = useState('ALL')
  const frames = pool?.frames || []
  const stats = pool?.stats || {}
  const rlWeights = pool?.rl_weights

  const filteredEvents =
    filterType === 'ALL'
      ? events
      : events.filter((e) => e.type === filterType)

  const hitRatePct = ((stats.hit_rate || 0) * 100).toFixed(1)
  const missRatePct = ((stats.miss_rate || 0) * 100).toFixed(1)

  return (
    <div className="flex flex-col gap-4 h-full">
      {/* Editorial Section Bar */}
      <div className="flex flex-wrap items-center justify-between gap-2 pb-3 border-b border-rule">
        <div className="flex items-center gap-3">
          <span className="font-mono text-[10px] uppercase tracking-[0.16em] text-eyebrow">
            Live Memory
          </span>
          <span className="text-rule">/</span>
          <h2 className="font-serif text-lg font-semibold text-ink">
            Buffer Pool <span className="italic text-accent">Frames</span>
          </h2>
          <span className="font-mono text-[11px] px-2 py-0.5 border border-rule bg-surface text-muted">
            {stats.occupied_frames ?? 0} / {stats.total_frames ?? frames.length}
          </span>
        </div>

        <div className="flex items-center gap-2">
          <select
            value={replaySpeed}
            onChange={(e) => setReplaySpeed(Number(e.target.value))}
            title="Event animation replay speed"
            className="font-mono text-[11px] bg-surface border border-rule px-2.5 py-1.5 text-ink focus:outline-none focus:border-accent"
          >
            <option value={0}>Instant</option>
            <option value={120}>Fast (120ms)</option>
            <option value={300}>Slow (300ms)</option>
          </select>

          {events.length > 0 && onReplay && (
            <button
              onClick={onReplay}
              disabled={isReplaying}
              className="flex items-center gap-1 font-mono text-[11px] uppercase tracking-wider px-3 py-1.5 bg-surface hover:bg-subtle border border-rule text-ink transition disabled:opacity-50"
            >
              <Play className="w-3 h-3" />
              {isReplaying ? 'Replaying' : 'Replay'}
            </button>
          )}

          <button
            onClick={onFlush}
            className="flex items-center gap-1.5 font-mono text-[11px] uppercase tracking-wider px-3 py-1.5 bg-surface hover:bg-accentLight border border-ink/25 hover:border-accent text-ink hover:text-accent transition"
            title="Flush all dirty frames to disk"
          >
            <HardDrive className="w-3.5 h-3.5" />
            Flush Dirty
          </button>
        </div>
      </div>

      {/* Live Stats Row */}
      <div
        className={`grid border border-rule bg-surface divide-x divide-y divide-rule ${
          compact ? 'grid-cols-3' : 'grid-cols-3 sm:grid-cols-6'
        }`}
      >
        <StatCell label="Hits" value={stats.hits ?? 0} accent="text-sage" />
        <StatCell label="Misses" value={stats.misses ?? 0} accent="text-ochre" />
        <StatCell label="Hit Rate" value={`${hitRatePct}%`} accent="text-ink" />
        <StatCell label="Miss Rate" value={`${missRatePct}%`} accent="text-muted" />
        <StatCell label="Evictions" value={stats.evictions ?? 0} accent="text-accent" />
        <StatCell
          label="Avg Latency"
          value={`${(stats.avg_access_latency_us ?? 0).toFixed(1)} µs`}
          accent="text-ink"
        />
      </div>

      {/* Live RL Policy Weights */}
      {rlWeights && (
        <div className="bg-surface border border-rule px-4 py-3">
          <div className="flex flex-wrap items-center justify-between gap-2 text-xs mb-2">
            <span className="flex items-center gap-1.5 font-mono text-[10px] uppercase tracking-[0.14em] text-accent font-semibold">
              <Sparkles className="w-3.5 h-3.5" />
              Live RL Expert Weights · Full-Info Hedge
            </span>
            <span className="font-mono text-[11px] text-muted">
              Recency {(rlWeights.recency * 100).toFixed(0)}% · Zip-Freq{' '}
              {(rlWeights.zip_freq * 100).toFixed(0)}%
              {stats.bypasses > 0 ? ` · Bypasses ${stats.bypasses}` : ''}
            </span>
          </div>
          <div className="w-full h-2 overflow-hidden bg-subtle flex">
            <div
              className="bg-accent transition-all duration-300"
              style={{ width: `${(rlWeights.recency || 0) * 100}%` }}
            />
            <div
              className="bg-ink transition-all duration-300"
              style={{ width: `${(rlWeights.zip_freq || 0) * 100}%` }}
            />
          </div>
        </div>
      )}

      {/* Frame Grid */}
      <div className="bg-surface border border-rule p-4">
        <div
          className={`grid gap-2.5 ${
            compact
              ? 'grid-cols-4'
              : 'grid-cols-2 sm:grid-cols-4 md:grid-cols-4 lg:grid-cols-8'
          }`}
        >
          {frames.map((frame) => {
            const hl = frameHighlights?.[frame.frame_id]
            const tableCls = frame.occupied
              ? TABLE_STYLES[frame.table_name] ||
                'border-ink/25 bg-subtle text-ink'
              : 'border-rule bg-paper/70 text-eyebrow'

            const animCls =
              hl === 'HIT'
                ? 'animate-hit-pulse border-sage ring-1 ring-sage/50'
                : hl === 'EVICT'
                ? 'animate-evict-flash border-accent ring-1 ring-accent/50'
                : hl === 'LOAD'
                ? 'animate-load-pop border-ink'
                : hl === 'WRITEBACK'
                ? 'border-ink ring-1 ring-ink/40'
                : ''

            return (
              <div
                key={frame.frame_id}
                className={`relative border p-2.5 transition-all duration-200 ${tableCls} ${animCls}`}
              >
                <div className="flex items-center justify-between text-[10px] font-mono">
                  <span className="opacity-70">F{frame.frame_id}</span>
                  {frame.occupied ? (
                    <span
                      className={`px-1 py-0.5 text-[9px] font-semibold tracking-wider ${
                        frame.is_dirty
                          ? 'bg-ochre text-white'
                          : 'bg-surface/80 text-muted border border-rule'
                      }`}
                    >
                      {frame.is_dirty ? 'DIRTY' : 'CLEAN'}
                    </span>
                  ) : (
                    <span className="text-[9px] uppercase tracking-wider opacity-60">
                      Empty
                    </span>
                  )}
                </div>

                {frame.occupied ? (
                  <div className="mt-2">
                    <div className="text-xs font-semibold truncate">
                      {frame.table_name}
                    </div>
                    <div className="flex items-center justify-between text-[11px] font-mono mt-0.5 opacity-85">
                      <span>p{frame.page_no ?? frame.page_id}</span>
                      <span className="text-[10px] opacity-65">
                        pin:{frame.pin_count}
                      </span>
                    </div>
                  </div>
                ) : (
                  <div className="mt-2.5 text-center text-xs opacity-40 font-mono">
                    —
                  </div>
                )}

                {hl && (
                  <span
                    className={`absolute -top-2 -right-1 text-[9px] font-mono font-semibold px-1.5 py-0.5 border shadow-sm ${
                      EVENT_BADGE[hl] || 'bg-surface text-ink border-rule'
                    }`}
                  >
                    {hl}
                  </span>
                )}
              </div>
            )
          })}
        </div>

        {/* Table Legend */}
        <div className="flex flex-wrap items-center gap-4 mt-3.5 pt-3 border-t border-rule text-[11px] font-mono text-muted">
          <span className="flex items-center gap-1.5">
            <span className="w-2.5 h-2.5 bg-navyLight border border-ink/30 inline-block" />
            students
          </span>
          <span className="flex items-center gap-1.5">
            <span className="w-2.5 h-2.5 bg-accentLight border border-accent/40 inline-block" />
            courses
          </span>
          <span className="flex items-center gap-1.5">
            <span className="w-2.5 h-2.5 bg-sageLight border border-sage/40 inline-block" />
            enrollments
          </span>
          <span className="ml-auto text-[10px] text-eyebrow">
            DISK READS: {stats.disk_reads ?? 0} · DISK WRITES: {stats.disk_writes ?? 0}
          </span>
        </div>
      </div>

      {/* Live Event Log */}
      <div className="flex-1 min-h-[190px] flex flex-col bg-surface border border-rule overflow-hidden">
        <div className="flex flex-wrap items-center justify-between gap-2 px-4 py-2.5 border-b border-rule bg-paper/60">
          <span className="font-mono text-[10px] uppercase tracking-[0.14em] text-ink font-semibold flex items-center gap-1.5">
            <Zap className="w-3.5 h-3.5 text-accent" />
            Event Stream ({filteredEvents.length})
          </span>
          <div className="flex flex-wrap items-center gap-1">
            {['ALL', 'HIT', 'MISS', 'LOAD', 'EVICT', 'WRITEBACK', 'BYPASS'].map(
              (t) => (
                <button
                  key={t}
                  onClick={() => setFilterType(t)}
                  className={`font-mono text-[10px] px-2 py-0.5 transition border ${
                    filterType === t
                      ? 'bg-ink text-paper border-ink'
                      : 'bg-surface text-muted border-transparent hover:border-rule'
                  }`}
                >
                  {t}
                </button>
              )
            )}
          </div>
        </div>

        <div className="flex-1 overflow-y-auto max-h-60 divide-y divide-rule/70 font-mono text-xs">
          {filteredEvents.length === 0 ? (
            <div className="p-8 text-center text-eyebrow text-xs font-sans">
              Execute a SQL query or workload to observe real page hits, misses, loads, and evictions.
            </div>
          ) : (
            [...filteredEvents].reverse().slice(0, 120).map((ev) => (
              <div
                key={ev.seq}
                className="flex items-center justify-between px-4 py-2 hover:bg-paper/70"
              >
                <div className="flex items-center gap-2.5 min-w-0">
                  <span className="text-eyebrow text-[10px] w-9">
                    #{ev.seq}
                  </span>
                  <span
                    className={`text-[10px] font-semibold px-1.5 py-0.5 border ${
                      EVENT_BADGE[ev.type] || 'bg-subtle text-ink border-rule'
                    }`}
                  >
                    {ev.type}
                  </span>
                  <span className="text-ink truncate">
                    {ev.table_name || 'table'} · p{ev.page_no ?? ev.page_id}
                  </span>
                  {ev.type === 'LOAD' && ev.victim_page_id != null && (
                    <span className="text-accent text-[11px] truncate">
                      ← evicted {ev.victim_table_name || ''} p
                      {ev.victim_page_no ?? ev.victim_page_id}
                    </span>
                  )}
                </div>
                <span className="text-muted text-[11px] shrink-0">
                  {ev.frame_id >= 0 ? `Frame ${ev.frame_id}` : 'Bypassed'}
                </span>
              </div>
            ))
          )}
        </div>
      </div>
    </div>
  )
}

function StatCell({ label, value, accent }) {
  return (
    <div className="px-3 py-2.5">
      <div className="font-mono text-[9px] uppercase tracking-[0.14em] text-eyebrow">
        {label}
      </div>
      <div className={`text-base font-bold font-mono mt-0.5 ${accent}`}>
        {value}
      </div>
    </div>
  )
}
