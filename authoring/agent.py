from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent
PATCH = ROOT / "authoring" / "dsh.patch.yml"
CONTENT = ROOT / "content" / "example.json"


def extract_json(text: str) -> dict:
    stripped = text.strip()
    fence = re.fullmatch(r"```(?:json)?\s*(.*?)\s*```", stripped, re.DOTALL)
    if fence:
        stripped = fence.group(1)
    value = json.loads(stripped)
    if not isinstance(value, dict):
        raise ValueError("agent result must be a JSON object")
    for key in ("base_version", "rationale", "operations", "scenarios"):
        if key not in value:
            raise ValueError(f"agent result is missing {key}")
    if not isinstance(value["operations"], list) or not isinstance(value["scenarios"], list):
        raise ValueError("operations and scenarios must be arrays")
    return value


def validate_change_set(value: dict, world_version: str) -> None:
    if value["base_version"] != world_version:
        raise ValueError("base_version does not match current content")
    if not isinstance(value["rationale"], str) or not value["rationale"].strip():
        raise ValueError("rationale must be a non-empty string")
    allowed_roots = ("npcs/", "intent_rules/", "topic_rules/", "responses/", "facts/", "events/", "clock/", "limits/")
    for operation in value["operations"]:
        if not isinstance(operation, dict):
            raise ValueError("each operation must be an object")
        if operation.get("op") not in ("add", "replace", "remove"):
            raise ValueError("operation has an invalid op")
        path = operation.get("path")
        if not isinstance(path, str) or not path.startswith(allowed_roots) or ".." in path:
            raise ValueError("operation path is outside the editable content roots")
        if "value" not in operation:
            raise ValueError("operation is missing value")
    for scenario in value["scenarios"]:
        if not isinstance(scenario, dict):
            raise ValueError("each scenario must be an object")
        for key in ("input", "expected_intent", "expected_decision", "expected_state"):
            if key not in scenario:
                raise ValueError(f"scenario is missing {key}")
        if not isinstance(scenario["expected_state"], dict):
            raise ValueError("expected_state must be an object")


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate an unapplied NPC content change set through dsh.")
    parser.add_argument("task")
    parser.add_argument("--output-dir", type=Path, default=ROOT / "authoring" / "out")
    args = parser.parse_args()

    content = CONTENT.read_text(encoding="utf-8")
    world_version = json.loads(content)["world_version"]
    prompt = f"""你是 NPC 内容作者，不是运行时。只输出一个 JSON 对象，不要使用 Markdown。
字段必须包含 base_version、rationale、operations、scenarios。
base_version 必须等于输入 world_version。operations 只描述内容数据的新增、修改、删除，不描述 C++ 内核修改，不自动假定会被合并。
每个 operation 包含 op、path、value；op 只能是 add、replace、remove。每个 scenario 包含 input、expected_intent、expected_decision、expected_state。
expected_decision 是引擎决策 ID，例如 answer、accept、refuse、already_rest、no_memory、no_belief，不是 responses 中的模板键。
expected_state 至少包含 committed、energy、mood、activity、location，并按当前引擎语义计算；greet 会让 mood 增加 1，committed 为 true。
不得编写 NPC 正式文案；所有显示文本使用 todo。不得包含密钥、网络地址或运行时凭据。
任务：{args.task}
当前内容：
{content}
"""
    dsh = shutil.which("dsh.cmd" if sys.platform == "win32" else "dsh")
    if dsh is None:
        raise RuntimeError("dsh executable was not found on PATH")
    completed = subprocess.run(
        [dsh, "headless", "--patch", str(PATCH), "-"],
        input=prompt,
        text=True,
        encoding="utf-8",
        capture_output=True,
        cwd=ROOT,
        timeout=600,
        check=False,
    )
    if completed.returncode != 0:
        sys.stderr.write(completed.stderr)
        return completed.returncode

    args.output_dir.mkdir(parents=True, exist_ok=True)
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    raw_path = args.output_dir / f"{stamp}.raw.txt"
    raw_path.write_text(completed.stdout, encoding="utf-8")
    try:
        change_set = extract_json(completed.stdout)
        validate_change_set(change_set, world_version)
    except (ValueError, json.JSONDecodeError) as error:
        sys.stderr.write(f"invalid agent change set; raw output: {raw_path}\n{error}\n")
        return 1

    output_path = args.output_dir / f"{stamp}.json"
    output_path.write_text(json.dumps(change_set, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(output_path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
