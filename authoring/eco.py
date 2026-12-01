from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent
PATCH = ROOT / "authoring" / "dsh.patch.yml"


def extract_json(text: str) -> dict:
    stripped = text.strip()
    fence = re.fullmatch(r"```(?:json)?\s*(.*?)\s*```", stripped, re.DOTALL)
    if fence:
        stripped = fence.group(1)
    value = json.loads(stripped)
    if not isinstance(value, dict):
        raise ValueError("Eco response must be a JSON object")
    return value


def run_eco(agent: str, prompt: str, output_dir: Path, session_id: str | None = None) -> tuple[dict, dict]:
    dsh = shutil.which("dsh.cmd" if sys.platform == "win32" else "dsh")
    if dsh is None:
        raise RuntimeError("dsh executable was not found on PATH")
    environment = dict(os.environ)
    environment["DSH_PERMISSION_MODE"] = "read-only"
    command = [dsh, "headless", "--patch", str(PATCH)]
    if session_id is not None:
        command += ["--session-id", session_id]
    command += ["--json", "-"]
    completed = subprocess.run(
        command,
        input=prompt,
        text=True,
        encoding="utf-8",
        capture_output=True,
        cwd=ROOT,
        timeout=600,
        check=False,
        env=environment,
    )
    output_dir.mkdir(parents=True, exist_ok=True)
    (output_dir / f"{agent}.jsonl").write_text(completed.stdout, encoding="utf-8")
    if completed.stderr:
        (output_dir / f"{agent}.stderr.txt").write_text(completed.stderr, encoding="utf-8")
    if completed.returncode != 0:
        raise RuntimeError(f"{agent} failed with exit code {completed.returncode}: {completed.stderr.strip()}")

    session_id = ""
    final_text = ""
    usage = {
        "inputTokens": 0,
        "outputTokens": 0,
        "totalTokens": 0,
        "cacheReadTokens": 0,
        "cacheWriteTokens": 0,
    }
    steps = 0
    for line in completed.stdout.splitlines():
        event = json.loads(line)
        if event.get("type") == "session":
            session_id = event["sessionId"]
        elif event.get("type") == "final":
            final_text = event.get("text", "")
        elif event.get("type") == "status" and event.get("phase") == "step_end":
            steps += 1
            for key, value in event.get("usage", {}).items():
                if key in usage:
                    usage[key] += int(value)
    if not final_text:
        raise RuntimeError(f"{agent} returned no final message")
    (output_dir / f"{agent}.final.txt").write_text(final_text, encoding="utf-8")
    metadata = {
        "agent": agent,
        "model": "deepseek-v4.1-flash-eco",
        "session_id": session_id,
        "steps": steps,
        "resumed_from": session_id,
        "usage": usage,
    }
    (output_dir / f"{agent}.usage.json").write_text(json.dumps(metadata, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return extract_json(final_text), metadata
