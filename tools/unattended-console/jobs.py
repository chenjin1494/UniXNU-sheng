# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Job runner with global mutation lock, SSE log fan-out, persistent audit log, and live UEFI USB log streamer."""
from __future__ import annotations

import json
import os
import queue
import signal
import subprocess
import threading
import time
import uuid
from collections import deque
from pathlib import Path


class EventHub:
    """Thread-safe pub/sub fan-out for Server-Sent Events."""

    def __init__(self, history_limit: int = 400) -> None:
        self._lock = threading.Lock()
        self._subs: list[queue.Queue] = []
        self._history: dict[str, deque[str]] = {}
        self._limit = history_limit

    def subscribe(self) -> queue.Queue:
        q: queue.Queue = queue.Queue(maxsize=256)
        with self._lock:
            self._subs.append(q)
        return q

    def unsubscribe(self, q: queue.Queue) -> None:
        with self._lock:
            if q in self._subs:
                self._subs.remove(q)

    def publish(self, event: str, payload: dict) -> None:
        msg = json.dumps(payload, ensure_ascii=False)
        with self._lock:
            if event in ("uefi_line", "job_line"):
                dq = self._history.setdefault(event, deque(maxlen=self._limit))
                dq.append(msg)
            dead: list[queue.Queue] = []
            for q in self._subs:
                try:
                    q.put_nowait((event, msg))
                except queue.Full:
                    dead.append(q)
            for q in dead:
                if q in self._subs:
                    self._subs.remove(q)

    def history(self, event: str) -> list[dict]:
        with self._lock:
            return [json.loads(x) for x in self._history.get(event, ())]


class JobManager:
    def __init__(self, state_dir: Path, hub: EventHub) -> None:
        self.state_dir = state_dir.resolve()
        self.jobs_dir = self.state_dir / "jobs"
        self.jobs_index_path = self.jobs_dir / "index.json"
        self.audit_path = self.state_dir / "audit.jsonl"
        self.jobs_dir.mkdir(parents=True, exist_ok=True)
        self.hub = hub
        self._mut_lock = threading.Lock()
        self._active_job: dict | None = None
        self._active_proc: subprocess.Popen | None = None
        self._jobs_meta: dict[str, dict] = {}
        self._uefi_proc: subprocess.Popen | None = None
        self._uefi_log_path: Path | None = None
        self._uefi_lock = threading.RLock()
        self._load_jobs_index()

    def _load_jobs_index(self) -> None:
        loaded: dict[str, dict] = {}
        if self.jobs_index_path.is_file():
            try:
                raw = json.loads(self.jobs_index_path.read_text(encoding="utf-8"))
                if isinstance(raw, list):
                    for item in raw:
                        if isinstance(item, dict) and item.get("id"):
                            if item.get("status") == "running":
                                item["status"] = "interrupted"
                            loaded[str(item["id"])] = item
            except Exception:
                pass
        # Backfill any orphaned *.log files not yet in index.json.
        for log_file in sorted(self.jobs_dir.glob("*.log"), key=lambda p: p.stat().st_mtime, reverse=True)[:50]:
            jid = log_file.stem
            if jid not in loaded:
                st = log_file.stat()
                loaded[jid] = {
                    "id": jid,
                    "kind": "history",
                    "title": jid,
                    "cmd": [],
                    "cwd": "",
                    "status": "archived",
                    "rc": None,
                    "started_at": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(st.st_mtime)),
                    "started_epoch": st.st_mtime,
                    "ended_at": None,
                    "log_path": str(log_file),
                }
        self._jobs_meta = loaded

    def _save_jobs_index_locked(self) -> None:
        try:
            items = sorted(self._jobs_meta.values(), key=lambda x: x.get("started_epoch", 0), reverse=True)[:100]
            tmp = self.jobs_index_path.with_suffix(".tmp")
            tmp.write_text(json.dumps(items, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
            tmp.replace(self.jobs_index_path)
        except Exception:
            pass

    def audit(self, action: str, source_ip: str, params: dict, ok: bool, detail: str = "") -> dict:
        rec = {
            "ts": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime()),
            "action": action,
            "ip": source_ip,
            "params": params,
            "ok": ok,
            "detail": detail[:400],
        }
        with self._mut_lock:
            with self.audit_path.open("a", encoding="utf-8") as fh:
                fh.write(json.dumps(rec, ensure_ascii=False) + "\n")
        self.hub.publish("audit", rec)
        return rec

    def read_audit(self, limit: int = 120) -> list[dict]:
        if not self.audit_path.is_file():
            return []
        lines = self.audit_path.read_text(encoding="utf-8", errors="replace").splitlines()
        out: list[dict] = []
        for line in lines[-limit:]:
            try:
                out.append(json.loads(line))
            except Exception:
                continue
        out.reverse()
        return out

    def active_job(self) -> dict | None:
        with self._mut_lock:
            return dict(self._active_job) if self._active_job else None

    def list_jobs(self, limit: int = 30) -> list[dict]:
        with self._mut_lock:
            items = list(self._jobs_meta.values())
        items.sort(key=lambda x: x["started_epoch"], reverse=True)
        return items[:limit]

    def get_job_log(self, job_id: str, tail: int = 400) -> str:
        log_path = self.jobs_dir / f"{job_id}.log"
        if not log_path.is_file():
            return ""
        lines = log_path.read_text(encoding="utf-8", errors="replace").splitlines()
        return "\n".join(lines[-tail:])

    def start_job(
        self,
        kind: str,
        title: str,
        cmd: list[str],
        cwd: Path,
        env: dict[str, str] | None = None,
        on_done=None,
    ) -> dict:
        with self._mut_lock:
            if self._active_job is not None:
                raise RuntimeError(f"Another task is already running: {self._active_job['title']}")
            job_id = f"{time.strftime('%Y%m%d-%H%M%S')}-{uuid.uuid4().hex[:6]}"
            log_path = self.jobs_dir / f"{job_id}.log"
            meta = {
                "id": job_id,
                "kind": kind,
                "title": title,
                "cmd": cmd,
                "cwd": str(cwd),
                "status": "running",
                "rc": None,
                "started_at": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime()),
                "started_epoch": time.time(),
                "ended_at": None,
                "log_path": str(log_path),
            }
            self._active_job = meta
            self._jobs_meta[job_id] = meta
            self._save_jobs_index_locked()

        merged_env = os.environ.copy()
        merged_env.pop("SDKROOT", None)
        if env:
            merged_env.update(env)

        def _runner() -> None:
            rc = -1
            try:
                with log_path.open("w", encoding="utf-8") as log_fh:
                    log_fh.write(f"$ {' '.join(cmd)}\n")
                    log_fh.flush()
                    self.hub.publish("job_status", meta)
                    proc = subprocess.Popen(
                        cmd,
                        cwd=str(cwd),
                        env=merged_env,
                        stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT,
                        text=True,
                        bufsize=1,
                        start_new_session=True,
                    )
                    with self._mut_lock:
                        self._active_proc = proc
                    assert proc.stdout is not None
                    for line in proc.stdout:
                        clean = line.rstrip("\n")
                        log_fh.write(clean + "\n")
                        log_fh.flush()
                        self.hub.publish("job_line", {"job_id": job_id, "line": clean})
                    rc = proc.wait()
            except Exception as exc:
                err_line = f"[console] job error: {exc}"
                with log_path.open("a", encoding="utf-8") as log_fh:
                    log_fh.write(err_line + "\n")
                self.hub.publish("job_line", {"job_id": job_id, "line": err_line})
            finally:
                with self._mut_lock:
                    meta["rc"] = rc
                    meta["status"] = "succeeded" if rc == 0 else "failed"
                    meta["ended_at"] = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime())
                    self._active_proc = None
                    self._active_job = None
                    self._save_jobs_index_locked()
                self.hub.publish("job_status", meta)
                if on_done is not None:
                    try:
                        on_done(meta)
                    except Exception:
                        pass

        threading.Thread(target=_runner, daemon=True, name=f"job-{job_id}").start()
        return dict(meta)

    def cancel_active_job(self) -> dict:
        with self._mut_lock:
            proc = self._active_proc
            meta = self._active_job
        if proc is None or meta is None:
            return {"ok": False, "error": "No active job"}
        try:
            os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
        except ProcessLookupError:
            pass
        return {"ok": True, "job_id": meta["id"]}

    def uefi_log_status(self) -> dict:
        with self._uefi_lock:
            alive = self._uefi_proc is not None and self._uefi_proc.poll() is None
            return {
                "running": alive,
                "pid": self._uefi_proc.pid if alive and self._uefi_proc else None,
                "log_path": str(self._uefi_log_path) if self._uefi_log_path else None,
            }

    def start_uefi_log(self, script_path: Path) -> dict:
        with self._uefi_lock:
            if self._uefi_proc is not None and self._uefi_proc.poll() is None:
                return self.uefi_log_status()
            if not script_path.is_file():
                raise FileNotFoundError(f"uefi-usb-log.py not found: {script_path}")
            log_dir = self.state_dir / "uefi-logs"
            log_dir.mkdir(parents=True, exist_ok=True)
            log_path = log_dir / f"uefi-{time.strftime('%Y%m%d-%H%M%S')}.log"
            self._uefi_log_path = log_path
            proc = subprocess.Popen(
                ["python3", str(script_path), "--wait", "0", "--follow", "-o", str(log_path)],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
            )
            self._uefi_proc = proc

        def _pump() -> None:
            assert proc.stdout is not None
            try:
                for line in proc.stdout:
                    self.hub.publish("uefi_line", {"ts": time.strftime("%H:%M:%S"), "line": line.rstrip("\r\n")})
            finally:
                with self._uefi_lock:
                    if self._uefi_proc is proc:
                        self._uefi_proc = None

        threading.Thread(target=_pump, daemon=True, name="uefi-usb-log").start()
        return self.uefi_log_status()

    def stop_uefi_log(self) -> dict:
        with self._uefi_lock:
            proc = self._uefi_proc
            self._uefi_proc = None
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                try:
                    proc.wait(timeout=1)
                except subprocess.TimeoutExpired:
                    pass
        if proc is not None and proc.stdout is not None:
            try:
                proc.stdout.close()
            except OSError:
                pass
        return {"running": False, "pid": None, "log_path": str(self._uefi_log_path) if self._uefi_log_path else None}
