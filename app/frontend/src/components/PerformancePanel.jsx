import React, { useEffect, useState } from 'react'
import {
  BarChart,
  Bar,
  LineChart,
  Line,
  XAxis,
  YAxis,
  CartesianGrid,
  Tooltip,
  Legend,
  ResponsiveContainer,
} from 'recharts'
import { Play, RefreshCw, Sparkles } from 'lucide-react'
import { api } from '../api/client'

const POLICY_TEXT_COLOR = {
  zip_zip_tree: '#1C2530',
  zip_zip_tree_ml: '#3B5978',
  zip_zip_tree_rl: '#9A432E',
  lru_k: '#A6631B',
  arc: '#2F6B4F',
  wtinylfu: '#5B4B7A',
}

export function PerformancePanel({ policies, currentPolicy, onWorkloadRan }) {
  const [workloads, setWorkloads] = useState({
    sql_workloads: [],
    synthetic_workloads: [],
  })
  const [mode, setMode] = useState('synthetic')
  const [selectedWorkload, setSelectedWorkload] = useState('changing_hotspot')
  const [selectedPolicies, setSelectedPolicies] = useState([
    'zip_zip_tree_rl',
    'arc',
    'wtinylfu',
    'lru_k',
    'zip_zip_tree',
  ])
  const [cacheSize, setCacheSize] = useState(128)
  const [nRequests, setNRequests] = useState(5000)

  const [comparing, setComparing] = useState(false)
  const [compareData, setCompareData] = useState(null)
  const [runningLiveSql, setRunningLiveSql] = useState(false)
  const [liveSqlSummary, setLiveSqlSummary] = useState(null)
  const [history, setHistory] = useState([])
  const [historyFilter, setHistoryFilter] = useState('')
  const [error, setError] = useState(null)

  useEffect(() => {
    api.getWorkloads().then(setWorkloads).catch(() => {})
    loadHistory()
  }, [])

  const loadHistory = async () => {
    try {
      const res = await api.getResults()
      setHistory(res.results || [])
    } catch {
      // ignore
    }
  }

  const handleModeChange = (nextMode) => {
    setMode(nextMode)
    if (nextMode === 'sql') {
      setSelectedWorkload(workloads.sql_workloads[0]?.id || 'shifting_hotspot_sql')
      setCacheSize(16)
    } else {
      setSelectedWorkload('changing_hotspot')
      setCacheSize(128)
    }
  }

  const togglePolicy = (name) => {
    setSelectedPolicies((prev) =>
      prev.includes(name) ? prev.filter((p) => p !== name) : [...prev, name]
    )
  }

  const handleCompare = async () => {
    if (selectedPolicies.length === 0) return
    setComparing(true)
    setError(null)
    try {
      const data = await api.comparePolicies({
        mode,
        workload: selectedWorkload,
        policies: selectedPolicies,
        cache_size: cacheSize,
        n_pages: 2000,
        n_requests: nRequests,
        seed: 42,
      })
      setCompareData(data)
    } catch (e) {
      setError(e.message)
    } finally {
      setComparing(false)
    }
  }

  const handleRunLiveSql = async (wlId) => {
    setRunningLiveSql(true)
    setError(null)
    try {
      const res = await api.runWorkload({ mode: 'sql', workload: wlId, seed: 42 })
      setLiveSqlSummary(res)
      onWorkloadRan?.(res)
    } catch (e) {
      setError(e.message)
    } finally {
      setRunningLiveSql(false)
    }
  }

  const availableWorkloads =
    mode === 'sql' ? workloads.sql_workloads : workloads.synthetic_workloads

  const chartData = (compareData?.results || []).map((r) => ({
    ...r,
    hitRatePct: Number((r.hit_rate * 100).toFixed(2)),
    adaptPct: Number((r.adaptability_score * 100).toFixed(2)),
    effSsdK: Number((r.effective_throughput_ssd_rps / 1000).toFixed(2)),
  }))

  const filteredHistory = historyFilter
    ? history.filter((h) => h.workload === historyFilter)
    : history

  return (
    <div className="flex flex-col gap-6">
      {/* Editorial Header */}
      <div className="pb-4 border-b border-rule">
        <div className="font-mono text-[10px] uppercase tracking-[0.18em] text-eyebrow mb-1">
          03 / Workloads & Benchmarks
        </div>
        <h2 className="font-serif text-3xl sm:text-4xl font-bold tracking-tight text-ink">
          Measuring adaptation across{' '}
          <span className="italic text-accent">every workload.</span>
        </h2>
      </div>

      {/* Live SQL Workloads */}
      <div className="bg-surface border border-rule p-5">
        <div className="flex flex-wrap items-center justify-between gap-2 mb-4 pb-3 border-b border-rule">
          <div>
            <div className="font-mono text-[10px] uppercase tracking-[0.14em] text-eyebrow">
              Live Execution · Active Policy: {currentPolicy}
            </div>
            <h3 className="font-serif text-xl font-semibold text-ink mt-0.5">
              SQL Workload Scripts
            </h3>
          </div>
          {liveSqlSummary && (
            <div className="font-mono text-xs px-3 py-1.5 bg-sageLight border border-sage/30 text-sage">
              {liveSqlSummary.workload}: {liveSqlSummary.n_queries} queries · Hit Rate{' '}
              {(liveSqlSummary.hit_rate * 100).toFixed(1)}% · Evictions{' '}
              {liveSqlSummary.evictions} ({liveSqlSummary.elapsed_ms} ms)
            </div>
          )}
        </div>

        <div className="grid grid-cols-1 md:grid-cols-3 gap-4">
          {workloads.sql_workloads.map((wl) => (
            <div
              key={wl.id}
              className="bg-paper/70 border border-rule p-4 flex flex-col justify-between gap-3"
            >
              <div>
                <div className="text-sm font-semibold text-ink">{wl.name}</div>
                <p className="text-xs text-muted mt-1 leading-relaxed">
                  {wl.description}
                </p>
              </div>
              <button
                onClick={() => handleRunLiveSql(wl.id)}
                disabled={runningLiveSql}
                className="self-start flex items-center gap-1.5 font-mono text-[11px] uppercase tracking-wider text-accent border-b border-accent pb-0.5 hover:opacity-75 transition disabled:opacity-40"
              >
                <Play className="w-3 h-3" />
                {runningLiveSql ? 'Running…' : 'Run on Live Pool ↗'}
              </button>
            </div>
          ))}
        </div>
      </div>

      {/* Side-by-Side Comparison */}
      <div className="bg-surface border border-rule p-5">
        <div className="flex flex-wrap items-center justify-between gap-3 mb-4 pb-3 border-b border-rule">
          <div>
            <div className="font-mono text-[10px] uppercase tracking-[0.14em] text-eyebrow">
              Controlled Experiment
            </div>
            <h3 className="font-serif text-xl font-semibold text-ink mt-0.5">
              Side-by-Side Policy Comparison
            </h3>
          </div>

          <div className="flex items-center border border-rule bg-paper text-xs font-mono">
            <button
              onClick={() => handleModeChange('synthetic')}
              className={`px-3 py-1.5 transition ${
                mode === 'synthetic'
                  ? 'bg-ink text-paper font-medium'
                  : 'text-muted hover:text-ink'
              }`}
            >
              Synthetic Traces
            </button>
            <button
              onClick={() => handleModeChange('sql')}
              className={`px-3 py-1.5 transition ${
                mode === 'sql'
                  ? 'bg-ink text-paper font-medium'
                  : 'text-muted hover:text-ink'
              }`}
            >
              SQL Workloads
            </button>
          </div>
        </div>

        <div className="grid grid-cols-1 lg:grid-cols-12 gap-3 mb-4">
          <div className="lg:col-span-4">
            <label className="block font-mono text-[10px] uppercase tracking-wider text-eyebrow mb-1">
              Workload
            </label>
            <select
              value={selectedWorkload}
              onChange={(e) => setSelectedWorkload(e.target.value)}
              className="w-full bg-paper border border-rule px-3 py-1.5 text-xs text-ink font-mono focus:outline-none focus:border-accent"
            >
              {availableWorkloads.map((w) => (
                <option key={w.id} value={w.id}>
                  {w.name}
                </option>
              ))}
            </select>
          </div>

          <div className="lg:col-span-2">
            <label className="block font-mono text-[10px] uppercase tracking-wider text-eyebrow mb-1">
              Cache Frames
            </label>
            <input
              type="number"
              min={8}
              max={512}
              value={cacheSize}
              onChange={(e) => setCacheSize(Number(e.target.value))}
              className="w-full bg-paper border border-rule px-3 py-1.5 text-xs text-ink font-mono focus:outline-none focus:border-accent"
            />
          </div>

          {mode === 'synthetic' && (
            <div className="lg:col-span-2">
              <label className="block font-mono text-[10px] uppercase tracking-wider text-eyebrow mb-1">
                Requests
              </label>
              <input
                type="number"
                min={500}
                max={50000}
                step={1000}
                value={nRequests}
                onChange={(e) => setNRequests(Number(e.target.value))}
                className="w-full bg-paper border border-rule px-3 py-1.5 text-xs text-ink font-mono focus:outline-none focus:border-accent"
              />
            </div>
          )}

          <div className="lg:col-span-4 flex items-end">
            <button
              onClick={handleCompare}
              disabled={comparing || selectedPolicies.length === 0}
              className="w-full flex items-center justify-center gap-1.5 px-4 py-2 bg-accent hover:bg-accent/90 text-paper font-mono text-[11px] uppercase tracking-wider font-semibold transition disabled:opacity-50"
            >
              <Play className="w-3.5 h-3.5" />
              {comparing ? 'Running Comparison…' : 'Compare Policies'}
            </button>
          </div>
        </div>

        {/* Policy toggles */}
        <div className="flex flex-wrap gap-2 mb-5">
          {policies.map((p) => {
            const active = selectedPolicies.includes(p.name)
            return (
              <button
                key={p.name}
                onClick={() => togglePolicy(p.name)}
                className={`font-mono text-[11px] px-3 py-1 border transition ${
                  active
                    ? 'bg-ink text-paper border-ink'
                    : 'bg-paper text-muted border-rule hover:border-ink/40'
                }`}
              >
                {p.label}
              </button>
            )
          })}
        </div>

        {error && (
          <div className="mb-4 p-3 bg-accentLight border border-accent/40 text-xs font-mono text-accent">
            {error}
          </div>
        )}

        {/* Comparison Charts */}
        {compareData && (
          <div className="grid grid-cols-1 lg:grid-cols-2 gap-5 mt-2">
            <div className="bg-paper/60 border border-rule p-4">
              <div className="font-mono text-[10px] uppercase tracking-[0.14em] text-ink font-semibold mb-3">
                Hit Rate & Adaptability (%) — {compareData.workload}
              </div>
              <div className="h-60">
                <ResponsiveContainer width="100%" height="100%">
                  <BarChart data={chartData}>
                    <CartesianGrid strokeDasharray="3 3" stroke="#DFDAD0" />
                    <XAxis dataKey="label" tick={{ fill: '#5A626D', fontSize: 11 }} />
                    <YAxis domain={[0, 100]} tick={{ fill: '#5A626D', fontSize: 11 }} />
                    <Tooltip
                      contentStyle={{
                        backgroundColor: '#FFFFFF',
                        borderColor: '#DFDAD0',
                        color: '#1C2530',
                        fontSize: 12,
                      }}
                    />
                    <Legend wrapperStyle={{ fontSize: 11 }} />
                    <Bar dataKey="hitRatePct" name="Hit Rate (%)" fill="#1C2530" radius={[2, 2, 0, 0]} />
                    <Bar dataKey="adaptPct" name="2nd-Half Adaptability (%)" fill="#9A432E" radius={[2, 2, 0, 0]} />
                  </BarChart>
                </ResponsiveContainer>
              </div>
            </div>

            <div className="bg-paper/60 border border-rule p-4">
              <div className="font-mono text-[10px] uppercase tracking-[0.14em] text-ink font-semibold mb-3">
                Effective SSD Throughput (k req/s) & Evictions
              </div>
              <div className="h-60">
                <ResponsiveContainer width="100%" height="100%">
                  <BarChart data={chartData}>
                    <CartesianGrid strokeDasharray="3 3" stroke="#DFDAD0" />
                    <XAxis dataKey="label" tick={{ fill: '#5A626D', fontSize: 11 }} />
                    <YAxis tick={{ fill: '#5A626D', fontSize: 11 }} />
                    <Tooltip
                      contentStyle={{
                        backgroundColor: '#FFFFFF',
                        borderColor: '#DFDAD0',
                        color: '#1C2530',
                        fontSize: 12,
                      }}
                    />
                    <Legend wrapperStyle={{ fontSize: 11 }} />
                    <Bar dataKey="effSsdK" name="Effective SSD Throughput (k req/s)" fill="#2F6B4F" radius={[2, 2, 0, 0]} />
                    <Bar dataKey="evictions" name="Evictions" fill="#9A432E" radius={[2, 2, 0, 0]} />
                  </BarChart>
                </ResponsiveContainer>
              </div>
            </div>

            {compareData.rl_weight_history?.length > 1 && (
              <div className="lg:col-span-2 bg-paper/60 border border-accent/35 p-4">
                <div className="font-mono text-[10px] uppercase tracking-[0.14em] text-accent font-semibold mb-3 flex items-center gap-1.5">
                  <Sparkles className="w-3.5 h-3.5" />
                  RL Expert Weight Evolution Over Time ({compareData.workload})
                </div>
                <div className="h-52">
                  <ResponsiveContainer width="100%" height="100%">
                    <LineChart data={compareData.rl_weight_history}>
                      <CartesianGrid strokeDasharray="3 3" stroke="#DFDAD0" />
                      <XAxis dataKey="clock" tick={{ fill: '#5A626D', fontSize: 11 }} />
                      <YAxis domain={[0, 1]} tick={{ fill: '#5A626D', fontSize: 11 }} />
                      <Tooltip
                        contentStyle={{
                          backgroundColor: '#FFFFFF',
                          borderColor: '#DFDAD0',
                          color: '#1C2530',
                          fontSize: 12,
                        }}
                      />
                      <Legend wrapperStyle={{ fontSize: 11 }} />
                      <Line type="monotone" dataKey="recency" name="w(recency)" stroke="#9A432E" dot={false} strokeWidth={2} />
                      <Line type="monotone" dataKey="zip_freq" name="w(zip_freq)" stroke="#1C2530" dot={false} strokeWidth={2} />
                    </LineChart>
                  </ResponsiveContainer>
                </div>
              </div>
            )}
          </div>
        )}
      </div>

      {/* Stored 3NF Benchmark History */}
      <div className="bg-surface border border-rule overflow-hidden">
        <div className="flex flex-wrap items-center justify-between gap-2 px-5 py-3.5 border-b border-rule bg-paper/60">
          <div>
            <div className="font-mono text-[10px] uppercase tracking-[0.14em] text-eyebrow">
              3NF SQLite · V_RUN_SUMMARY
            </div>
            <h3 className="font-serif text-lg font-semibold text-ink">
              Stored Benchmark History
            </h3>
          </div>
          <div className="flex items-center gap-2">
            <select
              value={historyFilter}
              onChange={(e) => setHistoryFilter(e.target.value)}
              className="font-mono text-xs bg-surface border border-rule px-2.5 py-1 text-ink"
            >
              <option value="">All workloads</option>
              {[...new Set(history.map((h) => h.workload))].map((w) => (
                <option key={w} value={w}>
                  {w}
                </option>
              ))}
            </select>
            <button
              onClick={loadHistory}
              className="flex items-center gap-1 font-mono text-[11px] uppercase tracking-wider px-3 py-1 bg-surface hover:bg-subtle border border-rule text-ink"
            >
              <RefreshCw className="w-3 h-3" />
              Refresh
            </button>
          </div>
        </div>

        <div className="overflow-x-auto max-h-80">
          {filteredHistory.length === 0 ? (
            <div className="p-8 text-center text-xs text-eyebrow">
              No stored runs found in benchmark.db yet.
            </div>
          ) : (
            <table className="w-full text-left border-collapse font-mono text-xs">
              <thead className="sticky top-0 bg-paper border-b border-rule text-ink">
                <tr>
                  <th className="px-4 py-2.5 text-[10px] uppercase tracking-wider">Policy</th>
                  <th className="px-4 py-2.5 text-[10px] uppercase tracking-wider">Workload</th>
                  <th className="px-4 py-2.5 text-[10px] uppercase tracking-wider">Cache</th>
                  <th className="px-4 py-2.5 text-[10px] uppercase tracking-wider">Hit Rate</th>
                  <th className="px-4 py-2.5 text-[10px] uppercase tracking-wider">Adaptability</th>
                  <th className="px-4 py-2.5 text-[10px] uppercase tracking-wider">Throughput (req/s)</th>
                  <th className="px-4 py-2.5 text-[10px] uppercase tracking-wider">Avg Latency (µs)</th>
                </tr>
              </thead>
              <tbody className="divide-y divide-rule/70">
                {filteredHistory.map((row) => (
                  <tr key={row.run_id} className="hover:bg-paper/70">
                    <td
                      className="px-4 py-2 font-semibold"
                      style={{ color: POLICY_TEXT_COLOR[row.policy] || '#1C2530' }}
                    >
                      {row.policy}
                    </td>
                    <td className="px-4 py-2 text-muted">{row.workload}</td>
                    <td className="px-4 py-2 text-eyebrow">{row.cache_size}</td>
                    <td className="px-4 py-2 text-sage font-medium">
                      {((row.hit_rate || 0) * 100).toFixed(2)}%
                    </td>
                    <td className="px-4 py-2 text-ink">
                      {((row.adaptability_score || 0) * 100).toFixed(2)}%
                    </td>
                    <td className="px-4 py-2 text-ink">
                      {Math.round(row.throughput_rps || 0).toLocaleString()}
                    </td>
                    <td className="px-4 py-2 text-muted">
                      {(row.avg_latency_us || 0).toFixed(2)}
                    </td>
                  </tr>
                ))}
              </tbody>
            </table>
          )}
        </div>
      </div>
    </div>
  )
}
