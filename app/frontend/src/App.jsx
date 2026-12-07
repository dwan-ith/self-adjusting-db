import React, { useEffect, useRef, useState } from 'react'
import { RotateCcw } from 'lucide-react'
import { api, connectEventSocket } from './api/client'
import { SqlWorkspace } from './components/SqlWorkspace'
import { BufferPoolVisualizer } from './components/BufferPoolVisualizer'
import { PerformancePanel } from './components/PerformancePanel'
import { AboutPanel } from './components/AboutPanel'

export default function App() {
  const [activeTab, setActiveTab] = useState('sql')
  const [wsStatus, setWsStatus] = useState('connecting')
  const [policies, setPolicies] = useState([])
  const [selectedPolicy, setSelectedPolicy] = useState('zip_zip_tree_rl')
  const [nFrames, setNFrames] = useState(16)
  const [schema, setSchema] = useState({ tables: [], page_size_bytes: 1024 })

  const [pool, setPool] = useState({ frames: [], stats: {} })
  const [events, setEvents] = useState([])
  const [frameHighlights, setFrameHighlights] = useState({})
  const [replaySpeed, setReplaySpeed] = useState(120)
  const [isReplaying, setIsReplaying] = useState(false)

  const [sql, setSql] = useState(
    'SELECT id, name, branch, cgpa FROM students WHERE id = 42;'
  )
  const [queryStatus, setQueryStatus] = useState('idle')
  const [queryResult, setQueryResult] = useState(null)
  const [queryError, setQueryError] = useState(null)
  const [backendError, setBackendError] = useState(null)

  const replayTimerRef = useRef(null)

  const loadInitial = async () => {
    try {
      setBackendError(null)
      const [polRes, schRes, poolRes] = await Promise.all([
        api.getPolicies(),
        api.getSchema(),
        api.getPool(),
      ])
      setPolicies(polRes.policies || [])
      setSchema(schRes)
      setPool(poolRes)
      setSelectedPolicy(poolRes.policy)
      setNFrames(poolRes.n_frames)
    } catch (e) {
      setBackendError(`Backend unreachable: ${e.message}`)
    }
  }

  useEffect(() => {
    loadInitial()
    const disconnect = connectEventSocket(
      (msg) => {
        if (msg.kind === 'snapshot' && msg.pool) {
          setPool(msg.pool)
        } else if (msg.kind === 'events' && msg.events?.length) {
          setEvents((prev) => {
            const seen = new Set(prev.map((x) => x.seq))
            const fresh = msg.events.filter((e) => !seen.has(e.seq))
            return [...prev, ...fresh].slice(-500)
          })
        }
      },
      (st) => setWsStatus(st)
    )
    return () => {
      disconnect()
      if (replayTimerRef.current) clearTimeout(replayTimerRef.current)
    }
  }, [])

  const animateEvents = (evList, finalPool) => {
    if (replayTimerRef.current) clearTimeout(replayTimerRef.current)
    if (!evList?.length || replaySpeed === 0) {
      if (finalPool) setPool(finalPool)
      if (evList?.length) {
        const last = evList[evList.length - 1]
        if (last.frame_id >= 0) {
          setFrameHighlights({ [last.frame_id]: last.type })
          setTimeout(() => setFrameHighlights({}), 800)
        }
      }
      return
    }

    const slice = evList.slice(-25)
    setIsReplaying(true)
    let idx = 0

    const step = () => {
      if (idx >= slice.length) {
        setIsReplaying(false)
        setFrameHighlights({})
        if (finalPool) setPool(finalPool)
        return
      }
      const ev = slice[idx]
      if (ev.frame_id >= 0) {
        setFrameHighlights({ [ev.frame_id]: ev.type })
      }
      idx += 1
      replayTimerRef.current = setTimeout(step, replaySpeed)
    }
    step()
  }

  const handleRunQuery = async (queryText) => {
    setQueryStatus('running')
    setQueryError(null)
    try {
      const res = await api.runQuery(queryText)
      setQueryResult(res)
      setQueryStatus('success')
      if (res.pool) setPool(res.pool)
      if (res.events?.length) {
        setEvents((prev) => {
          const seen = new Set(prev.map((x) => x.seq))
          const fresh = res.events.filter((e) => !seen.has(e.seq))
          return [...prev, ...fresh].slice(-500)
        })
        animateEvents(res.events, res.pool)
      }
      const upper = queryText.trim().toUpperCase()
      if (
        upper.startsWith('CREATE') ||
        upper.startsWith('DROP') ||
        upper.startsWith('INSERT') ||
        upper.startsWith('DELETE')
      ) {
        api.getSchema().then(setSchema).catch(() => {})
      }
    } catch (e) {
      setQueryStatus('error')
      setQueryError({ message: e.message, errorType: e.errorType })
    }
  }

  const handleReset = async (newPolicy = selectedPolicy, newFrames = nFrames) => {
    try {
      const res = await api.resetSession(newPolicy, newFrames)
      setSelectedPolicy(res.policy)
      setNFrames(res.n_frames)
      setPool(res)
      setEvents([])
      setFrameHighlights({})
    } catch (e) {
      setBackendError(e.message)
    }
  }

  const handleFlush = async () => {
    try {
      const res = await api.flushPool()
      if (res.pool) setPool(res.pool)
    } catch (e) {
      setBackendError(e.message)
    }
  }

  const handleWorkloadRan = (res) => {
    if (res.pool) setPool(res.pool)
    if (res.events?.length) {
      setEvents((prev) => {
        const seen = new Set(prev.map((x) => x.seq))
        const fresh = res.events.filter((e) => !seen.has(e.seq))
        return [...prev, ...fresh].slice(-500)
      })
      animateEvents(res.events, res.pool)
    }
  }

  return (
    <div className="min-h-screen flex flex-col bg-paper text-ink">
      {/* Editorial Top Navigation Bar */}
      <header className="sticky top-0 z-20 bg-paper/95 backdrop-blur border-b border-rule">
        <div className="max-w-[1440px] mx-auto px-5 sm:px-8 py-3.5 flex flex-wrap items-center justify-between gap-4">
          {/* Left: Serif Monogram + Title */}
          <div className="flex items-center gap-3">
            <span className="font-serif text-xl font-bold tracking-tight text-ink">
              ZZ
            </span>
            <span className="h-4 w-px bg-rule" />
            <span className="font-mono text-[10px] uppercase tracking-[0.16em] text-muted hidden sm:inline">
              Self-Adjusting Buffer Cache
            </span>
          </div>

          {/* Center: Clean Editorial Uppercase Nav Links */}
          <nav className="flex items-center gap-6 overflow-x-auto">
            {[
              { id: 'sql', label: 'SQL Workspace' },
              { id: 'pool', label: 'Buffer Pool' },
              { id: 'perf', label: 'Benchmarks' },
              { id: 'about', label: 'Architecture' },
            ].map((item) => (
              <button
                key={item.id}
                onClick={() => setActiveTab(item.id)}
                className={`font-mono text-[11px] uppercase tracking-[0.14em] pb-1 transition border-b ${
                  activeTab === item.id
                    ? 'text-accent border-accent font-semibold'
                    : 'text-ink/80 border-transparent hover:text-accent'
                }`}
              >
                {item.label}
              </button>
            ))}
          </nav>

          {/* Right: Policy / Frames / Reset / Live */}
          <div className="flex flex-wrap items-center gap-2.5">
            <div className="flex items-center gap-1.5 bg-surface border border-rule px-2.5 py-1">
              <span className="font-mono text-[10px] uppercase tracking-wider text-eyebrow">
                Policy
              </span>
              <select
                value={selectedPolicy}
                onChange={(e) => handleReset(e.target.value, nFrames)}
                className="bg-transparent font-mono text-xs font-semibold text-accent focus:outline-none cursor-pointer"
              >
                {policies.map((p) => (
                  <option key={p.name} value={p.name} className="bg-surface text-ink">
                    {p.label}
                  </option>
                ))}
              </select>
            </div>

            <div className="flex items-center gap-1.5 bg-surface border border-rule px-2 py-1">
              <span className="font-mono text-[10px] uppercase tracking-wider text-eyebrow">
                Frames
              </span>
              <select
                value={nFrames}
                onChange={(e) => handleReset(selectedPolicy, Number(e.target.value))}
                className="bg-transparent font-mono text-xs font-semibold text-ink focus:outline-none cursor-pointer"
              >
                {[8, 16, 24, 32, 64].map((n) => (
                  <option key={n} value={n} className="bg-surface">
                    {n}
                  </option>
                ))}
              </select>
            </div>

            <button
              onClick={() => handleReset(selectedPolicy, nFrames)}
              className="flex items-center gap-1 font-mono text-[10px] uppercase tracking-[0.12em] text-accent border-b border-accent pb-0.5 hover:opacity-75 transition"
              title="Reset buffer pool to cold state"
            >
              <RotateCcw className="w-3 h-3" />
              Reset
            </button>

            <span
              className={`font-mono text-[10px] uppercase tracking-wider flex items-center gap-1.5 pl-1 ${
                wsStatus === 'connected' ? 'text-sage' : 'text-accent'
              }`}
            >
              <span
                className={`w-1.5 h-1.5 rounded-full ${
                  wsStatus === 'connected' ? 'bg-sage' : 'bg-accent'
                }`}
              />
              {wsStatus === 'connected' ? 'Live' : 'Offline'}
            </span>
          </div>
        </div>
      </header>

      {backendError && (
        <div className="bg-accentLight border-b border-accent/40 px-6 py-2 text-xs font-mono text-accent flex items-center justify-between">
          <span>{backendError}</span>
          <button onClick={loadInitial} className="underline font-semibold">
            Retry
          </button>
        </div>
      )}

      {/* Main Editorial Canvas */}
      <main className="flex-1 max-w-[1440px] w-full mx-auto px-5 sm:px-8 py-6">
        {activeTab === 'sql' && (
          <SqlWorkspace
            sql={sql}
            setSql={setSql}
            onRunQuery={handleRunQuery}
            queryStatus={queryStatus}
            queryResult={queryResult}
            queryError={queryError}
            schema={schema}
            onRefreshSchema={() => api.getSchema().then(setSchema).catch(() => {})}
            pool={pool}
            events={events}
            frameHighlights={frameHighlights}
            onFlush={handleFlush}
            onReplay={() => animateEvents(events, pool)}
            replaySpeed={replaySpeed}
            setReplaySpeed={setReplaySpeed}
            isReplaying={isReplaying}
          />
        )}

        {activeTab === 'pool' && (
          <div className="flex flex-col gap-5">
            <div className="pb-4 border-b border-rule">
              <div className="font-mono text-[10px] uppercase tracking-[0.18em] text-eyebrow mb-1">
                02 / Buffer Pool Visualizer
              </div>
              <h2 className="font-serif text-3xl sm:text-4xl font-bold tracking-tight text-ink">
                Inspect every frame, hit, and{' '}
                <span className="italic text-accent">eviction.</span>
              </h2>
            </div>
            <BufferPoolVisualizer
              pool={pool}
              events={events}
              frameHighlights={frameHighlights}
              onFlush={handleFlush}
              onReplay={() => animateEvents(events, pool)}
              replaySpeed={replaySpeed}
              setReplaySpeed={setReplaySpeed}
              isReplaying={isReplaying}
            />
          </div>
        )}

        {activeTab === 'perf' && (
          <PerformancePanel
            policies={policies}
            currentPolicy={selectedPolicy}
            onWorkloadRan={handleWorkloadRan}
          />
        )}

        {activeTab === 'about' && <AboutPanel />}
      </main>
    </div>
  )
}
