#!/usr/bin/env python3
"""Regenerate the bundled Kick default emote set.

Whisper ships Kick's built-in Global and Emojis groups so the picker is
populated on first launch instead of fetching every default emote from Kick
again. This script is the only writer of resources/kick-emotes:

  * reads https://kick.com/emotes/<slug> anonymously,
  * keeps the Global and Emojis groups,
  * writes one first-frame WebP still per emote (max 96 px, no upscaling),
  * writes a deterministic id/name manifest.

Usage:
    python tools/kick-defaults/generate.py [--slug lastdudestanding]

Requires Pillow with WebP support (pip install pillow).
"""

from __future__ import annotations

import argparse
import io
import json
import pathlib
import sys
import urllib.request

from PIL import Image

API = "https://kick.com/emotes/{slug}"
CDN = "https://files.kick.com/emotes/{id}/fullsize"
USER_AGENT = "Whisper/0.5.1 (+https://github.com/ThisIsDara/Whisper)"
GROUPS = ("global", "emojis")
MAX_PX = 96
QUALITY = 90

ROOT = pathlib.Path(__file__).resolve().parents[2]
OUT_DIR = ROOT / "resources" / "kick-emotes"


def fetch(url: str) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(request, timeout=45) as response:
        return response.read()


def first_frame_webp(payload: bytes) -> bytes:
    image = Image.open(io.BytesIO(payload))
    image.seek(0)
    frame = image.convert("RGBA")
    width, height = frame.size
    scale = min(1.0, MAX_PX / max(width, height))
    if scale < 1.0:
        frame = frame.resize(
            (max(1, round(width * scale)), max(1, round(height * scale))),
            Image.LANCZOS,
        )
    buffer = io.BytesIO()
    frame.save(buffer, format="WEBP", quality=QUALITY, method=6)
    return buffer.getvalue()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--slug", default="lastdudestanding")
    args = parser.parse_args()

    body = json.loads(fetch(API.format(slug=args.slug)))
    if not isinstance(body, list):
        print("kick.com/emotes returned no group array", file=sys.stderr)
        return 1

    emotes: list[dict[str, str]] = []
    for group in body:
        name = (group.get("name") or "").strip()
        if name.lower() not in GROUPS:
            continue
        for emote in group.get("emotes") or []:
            emote_id = str(emote.get("id", ""))
            emote_name = (emote.get("name") or "").strip()
            if not emote_id.isdigit() or not emote_name:
                continue
            emotes.append({"id": emote_id, "name": emote_name, "group": name})

    ids = [emote["id"] for emote in emotes]
    if len(ids) != len(set(ids)):
        print("duplicate emote ids in the source groups", file=sys.stderr)
        return 1

    emotes.sort(key=lambda item: (item["group"].lower(), item["name"].lower()))

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    keep = {f"{emote['id']}.webp" for emote in emotes}
    wrote = 0
    for emote in emotes:
        try:
            payload = fetch(CDN.format(id=emote["id"]))
            still = first_frame_webp(payload)
        except Exception as error:  # noqa: BLE001 - report and fail the run
            print(f"failed {emote['id']} {emote['name']}: {error}", file=sys.stderr)
            return 1
        (OUT_DIR / f"{emote['id']}.webp").write_bytes(still)
        wrote += len(still)

    for stale in OUT_DIR.glob("*.webp"):
        if stale.name not in keep:
            stale.unlink()

    manifest = {
        "version": 1,
        "source": API.format(slug=args.slug),
        "groups": [item for item in ("Global", "Emojis")],
        "note": "Kick's built-in Global and Emojis emotes; still frames only.",
        "emotes": emotes,
    }
    (OUT_DIR / "kick-emotes.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=True) + "\n", encoding="utf-8"
    )

    print(
        f"wrote {len(emotes)} emotes, {wrote / 1024:.1f} KiB of WebP, "
        f"manifest {OUT_DIR / 'kick-emotes.json'}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
