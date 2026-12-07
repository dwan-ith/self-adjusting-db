const API_BASE = ''

async function request(path, options = {}) {
  const res = await fetch(`${API_BASE}${path}`, {
    headers: { 'Content-Type': 'application/json', ...(options.headers || {}) },
    ...options,
  })
  const text = await res.text()
  let data = null
  try {
    data = text ? JSON.parse(text) : null
  } catch {
    data = { detail: text }
  }
  if (!res.ok) {
    const detail = data?.detail
    const msg =
      typeof detail === 'string'
        ? detail
        : detail?.message || `HTTP ${res.status}`
    const err = new Error(msg)
    err.errorType = detail?.error_type || 'http_error'
    err.status = res.status
    throw err
  }
  return data
}

export const api = {
  health: () => request('/api/health'),
  getPolicies: () => request('/api/policies'),
  getSession: () => request('/api/session'),
  resetSession: (policy, n_frames) =>
    request('/api/session/reset', {
      method: 'POST',
      body: JSON.stringify({ policy, n_frames }),
    }),
  getSchema: () => request('/api/schema'),
  runQuery: (sql) =>
    request('/api/query', {
      method: 'POST',
      body: JSON.stringify({ sql }),
    }),
  getPool: () => request('/api/pool'),
  flushPool: () => request('/api/pool/flush', { method: 'POST' }),
  getWorkloads: () => request('/api/workloads'),
  runWorkload: (payload) =>
    request('/api/workloads/run', {
      method: 'POST',
      body: JSON.stringify(payload),
    }),
  comparePolicies: (payload) =>
    request('/api/compare', {
      method: 'POST',
      body: JSON.stringify(payload),
    }),
  getResults: (params = {}) => {
    const qs = new URLSearchParams(
      Object.entries(params).filter(([, v]) => v)
    ).toString()
    return request(`/api/results${qs ? `?${qs}` : ''}`)
  },
  seedDemo: () => request('/api/demo/seed', { method: 'POST' }),
}

export function connectEventSocket(onMessage, onStatus) {
  const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:'
  const url = `${proto}//${window.location.host}/ws/events`
  let ws = null
  let closed = false
  let timer = null

  function open() {
    if (closed) return
    ws = new WebSocket(url)
    ws.onopen = () => onStatus?.('connected')
    ws.onmessage = (evt) => {
      try {
        onMessage(JSON.parse(evt.data))
      } catch {
        // ignore malformed frames
      }
    }
    ws.onclose = () => {
      onStatus?.('disconnected')
      if (!closed) {
        timer = setTimeout(open, 2000)
      }
    }
    ws.onerror = () => {
      try {
        ws.close()
      } catch {
        // ignore
      }
    }
  }

  open()
  return () => {
    closed = true
    if (timer) clearTimeout(timer)
    if (ws) ws.close()
  }
}
