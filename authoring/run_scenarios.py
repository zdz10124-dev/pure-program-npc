from __future__ import annotations

import argparse
import json
import subprocess
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent


def main() -> int:
    parser = argparse.ArgumentParser(description="Replay generated NPC scenarios through the real CLI.")
    parser.add_argument("content", type=Path)
    parser.add_argument("scenarios", type=Path)
    parser.add_argument("--npc", default="village-chief")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()

    scenario_data = json.loads(args.scenarios.read_text(encoding="utf-8"))
    scenarios = scenario_data["scenarios"]
    commands = []
    for index, scenario in enumerate(scenarios):
        text = scenario["input"]
        if not isinstance(text, str) or "\n" in text or "\r" in text:
            raise ValueError(f"scenario {index} has an invalid input")
        commands.append(f"/say scenario-{index} {text}" if text else "")
    commands.append("/quit")

    executable = ROOT / "build" / "Release" / "npc_cli.exe"
    completed = subprocess.run(
        [str(executable), str(args.content.resolve()), args.npc, "--trace"],
        input="\n".join(commands) + "\n",
        text=True,
        encoding="utf-8",
        capture_output=True,
        cwd=ROOT,
        timeout=60,
        check=False,
    )
    if completed.returncode != 0:
        raise RuntimeError(completed.stderr)
    rows = [json.loads(line) for line in completed.stdout.splitlines()]
    if len(rows) != len(scenarios):
        raise RuntimeError(f"expected {len(scenarios)} responses, received {len(rows)}")

    results = []
    failures = []
    for index, (scenario, actual) in enumerate(zip(scenarios, rows, strict=True)):
        mismatches = []
        for field in ("expected_intent", "expected_status", "expected_decision"):
            if field in scenario:
                actual_field = field.removeprefix("expected_")
                if scenario[field] != actual.get(actual_field):
                    mismatches.append(f"{field}: expected {scenario[field]!r}, got {actual.get(actual_field)!r}")
        if scenario.get("topic") and actual.get("intent") == "ask_belief" and actual.get("status") == "ok":
            if scenario["topic"] != actual.get("fact_key"):
                mismatches.append(f"topic: expected {scenario['topic']!r}, got {actual.get('fact_key')!r}")
        if len(actual.get("text", "")) > 80:
            mismatches.append("output exceeds 80 Unicode codepoints")
        record = {"index": index, "input": scenario["input"], "actual": actual, "mismatches": mismatches}
        results.append(record)
        if mismatches:
            failures.append(record)

    report = {"total": len(results), "passed": len(results) - len(failures), "failed": len(failures), "results": results}
    output = args.output or args.scenarios.with_name("scenario-results.json")
    output.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"total": report["total"], "passed": report["passed"], "failed": report["failed"], "output": str(output)}, ensure_ascii=False))
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
