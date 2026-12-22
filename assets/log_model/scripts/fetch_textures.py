#!/usr/bin/env python3
"""Firelight / log-model: download CC0 PBR textures from Poly Haven.

Scope: writes only under assets/log_model/** and reports/log-model/**.
Run from workspace root:  py -3.10 assets/log_model/scripts/fetch_textures.py

Every downloaded map keeps its original file name. The manifest records the
asset page, the license page, the direct download URL, byte count, sha256 and
Pillow-decoded geometry. Nothing is fabricated: a failed download is recorded
as an error and omitted from the manifest maps list.
"""
from __future__ import annotations

import datetime as dt
import hashlib
import io
import json
import os
import sys
import time
import urllib.error
import urllib.request
from concurrent.futures import ThreadPoolExecutor, as_completed

from PIL import Image

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
OUT = os.path.join(ROOT, "assets", "log_model")
REPORTS = os.path.join(ROOT, "reports", "log-model")
EVID = os.path.join(REPORTS, "evidence")
UA = "Mozilla/5.0 (Windows NT 10.0) FirelightAssetFetch/1.0 (+local research prototype)"

# Poly Haven asset id -> our local material id, resolution, role of maps.
# 2k for the hero materials, 1k for supporting landscape/wood detail maps.
MATERIALS = [
    {
        "id": "bark_pine", "asset": "pine_bark", "res": "2k",
        "title": "Pine Bark", "role": "Наружная кора полена (свежая древесина)",
        "maps": ["Diffuse", "nor_dx", "Rough", "Displacement", "AO"],
        "note": "Крупночешуйчатая красно-коричневая кора. Tileable-скан, 2K JPG. Normal map в DirectX-соглашении (зелёный канал инвертирован относительно OpenGL).",
    },
    {
        "id": "charred_wood", "asset": "japanese_wooden_wall", "res": "2k",
        "title": "Japanese Wooden Wall (обугленные доски, якисуги)",
        "role": "Обугленная древесина / char для стадий горения",
        "maps": ["Diffuse", "nor_dx", "Rough", "Displacement", "AO"],
        "note": "Poly Haven помечает ассет тегом 'charred'. Это обугленные вертикальные доски (якисуги), а НЕ отдельные угли. Для фронта горения используется как char-текстура коры; угли/трещины процедурные.",
    },
    {
        "id": "brick_fired_clay", "asset": "medieval_red_brick", "res": "2k",
        "title": "Medieval Red Brick", "role": "Огнеупорная/печная кладка (обожжённая глина; не сертифицированный огнеупор)",
        "maps": ["Diffuse", "nor_dx", "Rough", "Displacement", "AO"],
        "note": "Реальный скан старой обожжённой кирпичной кладки. Отдельной CC0-текстуры сертифицированного шамотного/огнеупорного кирпича найти не удалось; это честный fired-clay кирпич для каминной облицовки, а не заявление о материале 'firebrick'.",
    },
    {
        "id": "ash_burned_ground", "asset": "burned_ground_01", "res": "2k",
        "title": "Burned Ground 01", "role": "Зола, обугленная почва, угольная крошка под поленьями",
        "maps": ["Diffuse", "nor_dx", "Rough", "Displacement", "AO"],
        "note": "Пепел + обугленный грунт + растительный детрит. Использовать как подложку/слой золы, не как монолитный пепел.",
    },
    {
        "id": "rock_surface", "asset": "rock_surface", "res": "1k",
        "title": "Rock Surface", "role": "Камень / каменная подложка топки",
        "maps": ["Diffuse", "nor_dx", "Rough", "Displacement", "AO"],
        "note": None,
    },
    {
        "id": "sand_01", "asset": "sand_01", "res": "1k",
        "title": "Sand 01", "role": "Песок / подсыпка топки",
        "maps": ["Diffuse", "nor_dx", "Rough", "Displacement", "AO"],
        "note": None,
    },
    {
        "id": "raw_wood_veneer", "asset": "ash_veneer", "res": "1k",
        "title": "Ash Veneer", "role": "Свежая древесина (референс волокон для торцов/сколов)",
        "maps": ["Diffuse", "nor_dx", "Rough", "Displacement", "AO"],
        "note": "Светлый ясень, гладкий шпон. Используется только как референс волокон; годовые кольца на торцах полена процедурные.",
    },
]

# Poly Haven file key -> short local role used by manifest and shaders.
ROLE = {
    "Diffuse": "albedo", "diff": "albedo",
    "nor_dx": "normal_dx", "nor_gl": "normal_gl",
    "Rough": "roughness", "rough": "roughness",
    "Displacement": "height", "disp": "height",
    "AO": "ao", "arm": "arm", "Bump": "bump",
}
PREFERRED_FORMATS = ("jpg", "png")


def now_iso():
    return dt.datetime.now(dt.timezone.utc).replace(microsecond=0).isoformat()


def fetch_bytes(url, timeout=60, attempts=3):
    last = None
    for n in range(attempts):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": UA})
            with urllib.request.urlopen(req, timeout=timeout) as r:
                return r.read(), r.status, r.headers.get("Content-Type")
        except Exception as e:  # noqa: BLE001 - recorded verbatim in evidence
            last = e
            time.sleep(1.5 * (n + 1))
    raise last


def fetch_chunked(url, total_size, dest, chunk=16384, workers=8):
    """Download a large asset via HTTP Range requests.

    The host network path stalls a long-lived download after ~24 KB (observed
    2026-12-19 for dl.polyhaven.org and acg-download.struffelproductions.com:
    headers + first bytes arrive, then the socket goes silent). Short ranged
    requests each complete in <1 s, so every chunk gets a fresh connection and
    a hard timeout. Returns (bytes, sha256, md5, n_chunks).
    """
    if total_size is None:
        req = urllib.request.Request(url, headers={"User-Agent": UA, "Range": "bytes=0-0"})
        with urllib.request.urlopen(req, timeout=25) as r:
            cr = r.headers.get("Content-Range", "")
            total_size = int(cr.split("/")[-1])

    def one(i):
        a = i * chunk
        b = min(total_size - 1, a + chunk - 1)
        want = b - a + 1
        last = None
        for attempt in range(3):
            try:
                req = urllib.request.Request(url, headers={
                    "User-Agent": UA, "Range": f"bytes={a}-{b}",
                    "Accept-Encoding": "identity", "Connection": "close",
                })
                with urllib.request.urlopen(req, timeout=25) as r:
                    if r.status not in (200, 206):
                        raise RuntimeError(f"HTTP {r.status}")
                    data = r.read()
                if len(data) != want:
                    raise RuntimeError(f"short chunk: {len(data)} != {want}")
                return i, data
            except Exception as e:  # noqa: BLE001
                last = e
                time.sleep(0.4 * (attempt + 1))
        raise RuntimeError(f"range {a}-{b}: {last!r}")

    n = (total_size + chunk - 1) // chunk
    parts = [None] * n
    with ThreadPoolExecutor(max_workers=workers) as ex:
        futs = [ex.submit(one, i) for i in range(n)]
        for f in as_completed(futs):
            i, data = f.result()
            parts[i] = data
    blob = b"".join(parts)
    if len(blob) != total_size:
        raise RuntimeError(f"assembled {len(blob)} != {total_size}")
    tmp = dest + ".part"
    with open(tmp, "wb") as f:
        f.write(blob)
    os.replace(tmp, dest)
    return blob, n


def fetch_text(url, dest):
    data, status, ctype = fetch_bytes(url, timeout=60)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    with open(dest, "wb") as f:
        f.write(data)
    return status, ctype, len(data)


def pick_file(files_obj, res):
    """Return (url, size, ext, res) for a Poly Haven files entry."""
    if not isinstance(files_obj, dict):
        return None
    resolutions = [res] + [r for r in ("2k", "1k") if r != res]
    for r in resolutions:
        if r not in files_obj:
            continue
        formats = files_obj[r]
        for fmt in PREFERRED_FORMATS:
            if fmt in formats:
                ent = formats[fmt]
                return ent.get("url"), ent.get("size"), fmt, r
    return None


def main():
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:  # noqa: BLE001
        pass
    os.makedirs(EVID, exist_ok=True)
    os.makedirs(os.path.join(OUT, "textures"), exist_ok=True)
    started = now_iso()

    # ---- license evidence (site-level and asset-level) -------------------
    lic_url = "https://polyhaven.com/license"
    try:
        status, ctype, n = fetch_text(lic_url, os.path.join(EVID, "polyhaven_license.html"))
        raw = open(os.path.join(EVID, "polyhaven_license.html"), "rb").read().decode("utf-8", "replace")
        # Extract short human-readable plain text for the evidence file.
        import re
        txt = re.sub(r"<script.*?</script>|<style.*?</style>", " ", raw, flags=re.S | re.I)
        txt = re.sub(r"<[^>]+>", " ", txt)
        txt = re.sub(r"\s+", " ", txt).strip()
        with open(os.path.join(EVID, "polyhaven_license.txt"), "w", encoding="utf-8") as f:
            f.write(f"URL: {lic_url}\nfetched_at: {now_iso()}\nhttp: {status}\n\n{txt[:8000]}\n")
        license_status = {"http": status, "bytes": n, "fetched_at": now_iso(), "file": "reports/log-model/evidence/polyhaven_license.html"}
        i = txt.lower().find("cc0")
        lic_quote = txt[max(0, i - 260): i + 260] if i >= 0 else ""
        print("license page", status, n, "cc0 quote:", lic_quote[:240])
    except Exception as e:  # noqa: BLE001
        license_status = {"error": repr(e), "fetched_at": now_iso()}
        lic_quote = ""
        print("license page ERR", repr(e))

    materials = []
    errors = []
    for m in MATERIALS:
        asset = m["asset"]
        page_url = f"https://polyhaven.com/a/{asset}"
        info_url = f"https://api.polyhaven.com/info/{asset}"
        files_url = f"https://api.polyhaven.com/files/{asset}"
        entry = {
            "id": m["id"], "title": m["title"], "role": m["role"], "provider": "Poly Haven",
            "asset_id": asset, "asset_page_url": page_url,
            "license": "CC0 1.0 Universal (Public Domain Dedication)",
            "license_url": lic_url, "license_verified_on_page": lic_quote,
            "note": m["note"], "requested_resolution": m["res"], "fetched_at": None,
            "authors": [], "dimensions_m": None, "maps": [], "errors": [],
        }
        try:
            info = json.loads(fetch_bytes(info_url)[0])
            entry["authors"] = info.get("authors", [])
            entry["dimensions_m"] = info.get("dimensions")
            entry["max_resolution"] = info.get("max_resolution")
            entry["provider_date_published"] = info.get("date_published")
            entry["provider_tags"] = info.get("tags", [])
            entry["provider_categories"] = info.get("categories", [])
            info_txt = json.dumps(info, ensure_ascii=False, indent=1)
            with open(os.path.join(EVID, f"api_info_{asset}.json"), "w", encoding="utf-8") as f:
                f.write(info_txt)
            # Asset page itself (JS app HTML, but proves the URL resolves and embeds metadata).
            st, ct, nb = fetch_text(page_url, os.path.join(EVID, f"page_{asset}.html"))
            entry["asset_page_http"] = st
            entry["asset_page_bytes"] = nb
        except Exception as e:  # noqa: BLE001
            entry["errors"].append(f"info/page: {e!r}")
            print(asset, "info/page ERR", repr(e))

        # Try to save a small excerpt of the asset page mentioning CC0 for evidence.
        ph = os.path.join(EVID, f"page_{asset}.html")
        if os.path.exists(ph):
            raw = open(ph, "rb").read().decode("utf-8", "replace")
            low = raw.lower()
            i = low.find("cc0")
            entry["asset_page_mentions_cc0"] = i >= 0
            if i >= 0:
                import re
                snip = raw[max(0, i - 200): i + 200]
                snip = re.sub(r"\s+", " ", snip)
                with open(os.path.join(EVID, f"page_{asset}_cc0_excerpt.txt"), "w", encoding="utf-8") as f:
                    f.write(snip + "\n")

        try:
            files = json.loads(fetch_bytes(files_url)[0])
            with open(os.path.join(EVID, f"api_files_{asset}.json"), "w", encoding="utf-8") as f:
                json.dump(files, f, ensure_ascii=False, indent=1)
        except Exception as e:  # noqa: BLE001
            entry["errors"].append(f"files api: {e!r}")
            errors.append((m["id"], "files", repr(e)))
            materials.append(entry)
            continue

        mat_dir = os.path.join(OUT, "textures", m["id"])
        os.makedirs(mat_dir, exist_ok=True)
        for key in m["maps"]:
            files_obj = files.get(key)
            picked = pick_file(files_obj, m["res"]) if files_obj else None
            if not picked:
                entry["errors"].append(f"map {key}: not offered by provider")
                continue
            url, size_hint, fmt, used_res = picked
            fname = os.path.basename(url.split("?")[0])
            local_abs = os.path.join(mat_dir, fname)
            local_rel = os.path.relpath(local_abs, OUT).replace("\\", "/")
            mrec = {
                "role": ROLE.get(key, key.lower()), "polyhaven_key": key,
                "source_file": fname, "local": local_rel, "url": url,
                "resolution": used_res, "format": fmt, "downloaded_at": now_iso(),
            }
            try:
                n_chunks = None
                if not (os.path.exists(local_abs) and os.path.getsize(local_abs) == size_hint):
                    data, n_chunks = fetch_chunked(url, size_hint, local_abs)
                with open(local_abs, "rb") as f:
                    data = f.read()
                if size_hint and len(data) != size_hint:
                    raise RuntimeError(f"size mismatch {len(data)} != {size_hint}")
                md5_expected = files_obj[used_res][fmt].get("md5")
                md5_actual = hashlib.md5(data).hexdigest()
                mrec["md5_expected_from_provider"] = md5_expected
                mrec["md5_actual"] = md5_actual
                mrec["md5_matches_provider"] = (md5_expected == md5_actual) if md5_expected else None
                mrec["downloaded_in_chunks"] = n_chunks
                mrec["bytes"] = len(data)
                mrec["sha256"] = hashlib.sha256(data).hexdigest()
                with Image.open(io.BytesIO(data)) as im:
                    im.verify()
                with Image.open(io.BytesIO(data)) as im:
                    im.load()
                    mrec["width"], mrec["height"] = im.size
                    mrec["mode"] = im.mode
                    mrec["pillow_format"] = im.format
                mrec["valid_pillow"] = True
                entry["maps"].append(mrec)
                print(f"  ok {m['id']:16s} {mrec['role']:11s} {used_res} {mrec['width']}x{mrec['height']} {mrec['bytes']/1e6:.2f} MB")
            except Exception as e:  # noqa: BLE001
                mrec["valid_pillow"] = False
                mrec["error"] = repr(e)
                entry["errors"].append(f"map {key}: {e!r}")
                errors.append((m["id"], key, repr(e)))
                print(f"  FAIL {m['id']} {key}: {e!r}")
        entry["fetched_at"] = now_iso()
        entry["dimensions_px"] = sorted({(mm.get("width"), mm.get("height")) for mm in entry["maps"]})
        materials.append(entry)

    manifest = {
        "schema": "firelight.log-model.sources.v1",
        "created_at": started, "updated_at": now_iso(),
        "scope": "assets/log_model/**; no changes outside subagent zone",
        "fetch_tool": "py -3.10 assets/log_model/scripts/fetch_textures.py (urllib + Pillow)",
        "note_on_dates": "Даты fetch — UTC, системные часы хоста (2026-12-19).",
        "providers": [{
            "name": "Poly Haven", "homepage": "https://polyhaven.com/",
            "license": "CC0 1.0 Universal (Public Domain Dedication)",
            "license_url": lic_url, "license_status": license_status,
            "license_quote": lic_quote,
            "terms_summary": "Poly Haven publishes all assets under CC0; attribution not required (saved evidence excerpt).",
        }],
        "not_found_or_rejected": [
            {"query": "ambientCG API q=charred|charcoal|burnt|coal|ash", "result": "0 релевантных материалов (charcoal -> Asphalt033), проверено 2026-12-19 через api.ambientcg.com/api/v2/full_json", "action": "не скачивалось"},
            {"item": "выделенная CC0 PBR-текстура огнеупорного (шамотного) кирпича", "result": "в Poly Haven и ambientCG не найдена за один проход поиска", "action": "использован реальный CC0-скан обожжённого кирпича medieval_red_brick; в отчёте это ограничение указано явно"},
        ],
        "materials": materials,
    }
    with open(os.path.join(OUT, "sources.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print(f"DONE materials={len(materials)} maps={sum(len(m['maps']) for m in materials)} errors={len(errors)}")
    for e in errors:
        print("ERR", e)
    return 0 if not errors else 1


if __name__ == "__main__":
    sys.exit(main())
