from __future__ import annotations

import json
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent


def main() -> None:
    runs = sorted({path for pattern in ("high-concurrency-*", "training-smoke*") for path in (ROOT / "build").glob(pattern) if path.is_dir()})
    usage_files = [path for run in runs for path in (run / "artifacts").glob("*.usage.json")]
    agents = [json.loads(path.read_text(encoding="utf-8")) for path in usage_files]
    totals = {key: 0 for key in ("inputTokens", "outputTokens", "totalTokens", "cacheReadTokens", "cacheWriteTokens")}
    for agent in agents:
        for key in totals:
            totals[key] += agent["usage"][key]
    score_totals = {key: 0 for key in ("fluency", "humanlike", "helpfulness")}
    evaluation_count = 0
    accepted = 0
    rejected = 0
    new_entries = 0
    for run in runs:
        manual = run / "manual-acceptance.json"
        if manual.exists():
            value = json.loads(manual.read_text(encoding="utf-8"))
            accepted += value["accepted_rounds"]
            new_entries += value["new_entries"]
        for path in run.glob("round-*-players.json"):
            transcripts = json.loads(path.read_text(encoding="utf-8"))
            for transcript in transcripts:
                for turn in transcript:
                    evaluation = turn.get("evaluation")
                    if not isinstance(evaluation, dict):
                        continue
                    evaluation_count += 1
                    for key in score_totals:
                        score_totals[key] += int(evaluation.get(key, 1))
        for path in run.glob("round-*-summary.json"):
            summary = json.loads(path.read_text(encoding="utf-8"))
            accepted += int(summary["accepted"])
            rejected += int(not summary["accepted"])
            new_entries += summary["new_entries"]
    report = {
        "runs": [str(run) for run in runs],
        "agent_sessions": len({agent["session_id"] for agent in agents}),
        "call_count": len(agents),
        "usage": totals,
        "evaluations": evaluation_count,
        "score_averages": {key: value / evaluation_count if evaluation_count else 0 for key, value in score_totals.items()},
        "accepted_rounds": accepted,
        "rejected_rounds": rejected,
        "accepted_new_entries_from_summaries": new_entries,
        "runtime_content_bytes": (ROOT / "content" / "village.json").stat().st_size,
    }
    print(json.dumps(report, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
