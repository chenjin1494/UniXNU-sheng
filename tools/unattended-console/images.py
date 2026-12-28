# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Boot image inventory, archiving, and known-good rollback management."""
from __future__ import annotations

import json
import shutil
import time
from pathlib import Path

from safety import SafetyError, parse_android_boot_header, sha256_file


class ImageStore:
    def __init__(self, workspace_root: Path, state_dir: Path) -> None:
        self.workspace_root = workspace_root.resolve()
        self.unixnu_out = self.workspace_root / "UniXNU" / "out" / "sheng"
        self.state_dir = state_dir.resolve()
        self.archive_dir = self.state_dir / "archive"
        self.meta_path = self.state_dir / "images.json"
        self.archive_dir.mkdir(parents=True, exist_ok=True)

    @property
    def allowed_flash_roots(self) -> list[Path]:
        return [self.unixnu_out, self.archive_dir]

    @property
    def allowed_reader_roots(self) -> list[Path]:
        return [self.unixnu_out, self.workspace_root / "UniXNU-sheng" / "out"]

    def _load_meta(self) -> dict:
        if not self.meta_path.is_file():
            return {"known_good": None, "notes": {}, "archives": []}
        try:
            data = json.loads(self.meta_path.read_text(encoding="utf-8"))
            data.setdefault("known_good", None)
            data.setdefault("notes", {})
            data.setdefault("archives", [])
            return data
        except Exception:
            return {"known_good": None, "notes": {}, "archives": []}

    def _save_meta(self, meta: dict) -> None:
        self.meta_path.parent.mkdir(parents=True, exist_ok=True)
        tmp = self.meta_path.with_suffix(".tmp")
        tmp.write_text(json.dumps(meta, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        tmp.replace(self.meta_path)

    def _describe(self, path: Path, kind: str, meta: dict, boot_json_data: dict | None = None) -> dict:
        st = path.stat()
        key = str(path.resolve())
        entry: dict = {
            "path": key,
            "name": path.name,
            "kind": kind,
            "size": st.st_size,
            "mtime": int(st.st_mtime),
            "mtime_iso": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(st.st_mtime)),
            "note": meta.get("notes", {}).get(key, ""),
            "is_known_good": meta.get("known_good") == key,
        }
        try:
            hdr = parse_android_boot_header(path)
            entry["header_version"] = hdr["header_version"]
            entry["kernel_size"] = hdr["kernel_size"]
        except SafetyError as exc:
            entry["header_error"] = str(exc)
        if boot_json_data:
            for k in ("image_sha256", "kernel_sha256", "fd_sha256", "dtb_sha256", "ramdisk_decoded_bytes"):
                if k in boot_json_data:
                    entry[k] = boot_json_data[k]
        return entry

    def list_images(self) -> dict:
        meta = self._load_meta()
        images: list[dict] = []
        readers: list[dict] = []
        if self.unixnu_out.is_dir():
            for boot_dir in sorted(self.unixnu_out.glob("*/*/boot")):
                bj_path = boot_dir / "boot.json"
                bj = None
                if bj_path.is_file():
                    try:
                        bj = json.loads(bj_path.read_text(encoding="utf-8"))
                    except Exception:
                        bj = None
                for img in sorted(boot_dir.glob("*.img")):
                    low = img.name.lower()
                    if "linux-log" in low:
                        readers.append(self._describe(img, "linux-reader", meta))
                    elif "linux-ref" in low:
                        continue
                    else:
                        use_bj = bj if (bj and bj.get("image_bytes") == img.stat().st_size and img.name in ("boot.img", "boot-12gb.img")) else None
                        images.append(self._describe(img, "unixnu-boot", meta, use_bj))
        for img in sorted(self.archive_dir.glob("*.img")):
            if "linux-log" not in img.name.lower():
                rec = next((r for r in meta.get("archives", []) if r.get("path") == str(img.resolve())), None)
                images.append(self._describe(img, "archive", meta, rec))
        images.sort(key=lambda x: x["mtime"], reverse=True)
        return {
            "images": images,
            "readers": readers,
            "known_good": meta.get("known_good"),
        }

    def archive_image(self, src_path: Path, note: str = "") -> dict:
        resolved = src_path.resolve()
        if not resolved.is_file():
            raise SafetyError(f"Image not found: {resolved}")
        if "linux-log" in resolved.name.lower():
            raise SafetyError("Refusing to archive linux-log reader image as a flashable boot image")
        allowed = False
        for root in self.allowed_flash_roots:
            try:
                resolved.relative_to(root)
                allowed = True
                break
            except ValueError:
                pass
        if not allowed:
            raise SafetyError(f"Path outside allowed image roots: {resolved}")
        parse_android_boot_header(resolved)
        digest = sha256_file(resolved)
        ts = time.strftime("%Y%m%d-%H%M%S", time.localtime())
        dest = self.archive_dir / f"{resolved.stem}-{ts}-{digest[:8]}.img"
        shutil.copy2(resolved, dest)
        meta = self._load_meta()
        rec = {
            "path": str(dest.resolve()),
            "source_path": str(resolved),
            "image_sha256": digest,
            "archived_at": ts,
            "note": note.strip()[:200],
        }
        bj_path = resolved.parent / "boot.json"
        if bj_path.is_file():
            try:
                bj = json.loads(bj_path.read_text(encoding="utf-8"))
                if bj.get("image_sha256") == digest:
                    for k in ("kernel_sha256", "fd_sha256", "dtb_sha256", "ramdisk_decoded_bytes"):
                        if k in bj:
                            rec[k] = bj[k]
            except Exception:
                pass
        meta["archives"].append(rec)
        if note.strip():
            meta["notes"][str(dest.resolve())] = note.strip()[:200]
        self._save_meta(meta)
        return rec

    def set_note(self, path_str: str, note: str) -> None:
        meta = self._load_meta()
        key = str(Path(path_str).resolve())
        meta["notes"][key] = note.strip()[:200]
        self._save_meta(meta)

    def mark_known_good(self, path_str: str, note: str = "") -> dict:
        target = Path(path_str).resolve()
        if not target.is_file():
            raise SafetyError(f"Image not found: {target}")
        if target.parent != self.archive_dir:
            rec = self.archive_image(target, note=note or "known-good snapshot")
            target = Path(rec["path"])
        else:
            parse_android_boot_header(target)
        meta = self._load_meta()
        meta["known_good"] = str(target)
        if note.strip():
            meta["notes"][str(target)] = note.strip()[:200]
        self._save_meta(meta)
        return {"known_good": str(target), "sha256": sha256_file(target)}

    def get_known_good(self) -> Path | None:
        meta = self._load_meta()
        kg = meta.get("known_good")
        if not kg:
            return None
        p = Path(kg).resolve()
        return p if p.is_file() else None
