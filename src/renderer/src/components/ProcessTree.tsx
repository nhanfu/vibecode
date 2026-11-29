import { useEffect, useMemo, useState } from 'react'
import { ChevronDown, ChevronRight, X } from 'lucide-react'
import type { AppProc, AppStats } from '../../../shared/types'
import { formatBytes } from './Chrome'

/** Opened by the command "Processes" (Ctrl+Shift+Esc), which dispatches this event. */
export const OPEN_PROCESS_TREE = 'open-process-tree'

interface Tree {
  roots: AppProc[]
  kids: Map<number, AppProc[]>
  groups: { id: string; count: number; cpu: number; memBytes: number }[]
}

/** The processes as a tree: each process hangs under its parent. A process whose parent is not in the list is a root. */
function buildTree(procs: AppProc[]): Tree {
  const known = new Set(procs.map((p) => p.pid))
  const kids = new Map<number, AppProc[]>()
  const roots: AppProc[] = []
  for (const p of procs) {
    if (known.has(p.ppid)) {
      const list = kids.get(p.ppid) ?? []
      list.push(p)
      kids.set(p.ppid, list)
    } else {
      roots.push(p)
    }
  }
  for (const list of kids.values()) list.sort((a, b) => a.pid - b.pid)
  roots.sort((a, b) => a.pid - b.pid)
  // the totals of each tab (group), busiest first
  const byGroup = new Map<string, { id: string; count: number; cpu: number; memBytes: number }>()
  for (const p of procs) {
    const g = byGroup.get(p.group) ?? { id: p.group, count: 0, cpu: 0, memBytes: 0 }
    g.count += 1
    g.cpu += p.cpu
    g.memBytes += p.memBytes
    byGroup.set(p.group, g)
  }
  const groups = [...byGroup.values()].sort((a, b) => b.cpu - a.cpu || b.memBytes - a.memBytes)
  return { roots, kids, groups }
}

/** The process view: the app's processes as a tree, with each tab's totals above it. Refreshes once a second while open. */
export function ProcessTree(): React.JSX.Element | null {
  const [open, setOpen] = useState(false)
  const [stats, setStats] = useState<AppStats | null>(null)
  const [collapsed, setCollapsed] = useState<Set<number>>(new Set())

  useEffect(() => {
    const show = (): void => setOpen(true)
    window.addEventListener(OPEN_PROCESS_TREE, show)
    return () => window.removeEventListener(OPEN_PROCESS_TREE, show)
  }, [])

  // Escape closes it (the capture phase: it runs before the other Escape handlers)
  useEffect(() => {
    if (!open) return
    const close = (e: KeyboardEvent): void => {
      if (e.key !== 'Escape') return
      e.stopPropagation()
      setOpen(false)
    }
    window.addEventListener('keydown', close, true)
    return () => window.removeEventListener('keydown', close, true)
  }, [open])

  // one reading a second, only while the view is open and the window is shown
  useEffect(() => {
    if (!open) return
    let alive = true
    let timer = 0
    const tick = async (): Promise<void> => {
      if (document.visibilityState === 'visible') {
        const next = await window.api.app.tree().catch(() => null)
        if (alive && next) setStats(next)
      }
      if (alive) timer = window.setTimeout(() => void tick(), 1000)
    }
    void tick()
    return () => {
      alive = false
      window.clearTimeout(timer)
    }
  }, [open])

  const tree = useMemo(() => buildTree(stats?.procs ?? []), [stats])

  if (!open) return null
  const toggle = (pid: number): void =>
    setCollapsed((prev) => {
      const next = new Set(prev)
      if (next.has(pid)) next.delete(pid)
      else next.add(pid)
      return next
    })

  const renderNode = (p: AppProc, depth: number): React.JSX.Element[] => {
    const children = tree.kids.get(p.pid) ?? []
    const isCollapsed = collapsed.has(p.pid)
    const out = [
      <div className="pt-row" key={`r${p.pid}`} title={p.cmd || p.name}>
        <span className="pt-name-cell" style={{ paddingLeft: depth * 16 }}>
          <button className="pt-caret" onClick={() => toggle(p.pid)} disabled={children.length === 0} aria-label={isCollapsed ? 'expand' : 'collapse'}>
            {children.length > 0 && (isCollapsed ? <ChevronRight size={12} /> : <ChevronDown size={12} />)}
          </button>
          <span className="pt-name">{p.name}</span>
        </span>
        <span className="pt-tab">{p.group !== 'app' ? p.group : ''}</span>
        <span className="pt-num">{p.cpu.toFixed(1)}%</span>
        <span className="pt-num">{formatBytes(p.memBytes)}</span>
        <span className="pt-pid">{p.pid}</span>
        <span className="pt-path" title={p.exe}>{p.exe}</span>
      </div>,
    ]
    if (!isCollapsed) for (const c of children) out.push(...renderNode(c, depth + 1))
    return out
  }

  return (
    <div className="pt-overlay" onMouseDown={(e) => { if (e.target === e.currentTarget) setOpen(false) }}>
      <div className="pt-dialog" role="dialog" aria-label="Processes">
        <div className="pt-head">
          <b>Processes</b>
          <span className="pt-sum">
            {stats ? `${stats.processes} processes · CPU ${stats.cpu.toFixed(1)}% · ${formatBytes(stats.memBytes)} of ${formatBytes(stats.memTotal)}` : 'Measuring…'}
          </span>
          <button className="icon-btn" onClick={() => setOpen(false)} aria-label="close"><X size={14} /></button>
        </div>
        <div className="pt-tabs">
          {tree.groups.map((g) => (
            <span className="pt-chip" key={g.id}>
              <b>{g.id}</b> {g.count} · {g.cpu.toFixed(1)}% · {formatBytes(g.memBytes)}
            </span>
          ))}
        </div>
        <div className="pt-row pt-head-row">
          <span>Process</span>
          <span>Tab</span>
          <span className="pt-num">CPU</span>
          <span className="pt-num">Memory</span>
          <span className="pt-num">ID</span>
          <span>Path</span>
        </div>
        <div className="pt-list">
          {tree.roots.length === 0 && <div className="pt-empty">{stats ? 'No processes' : ''}</div>}
          {tree.roots.flatMap((r) => renderNode(r, 0))}
        </div>
      </div>
    </div>
  )
}
