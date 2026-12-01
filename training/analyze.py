from __future__ import annotations

import argparse
import json
from collections import Counter
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent


def main() -> None:
    parser = argparse.ArgumentParser(description="Summarize live NPC training quality without counting log bytes as content.")
    parser.add_argument("--run-dir", type=Path)
    args = parser.parse_args()
    run = args.run_dir or sorted((ROOT / "build").glob("high-concurrency-*"), key=lambda path: path.stat().st_mtime)[-1]
    rounds = []
    issues = Counter()
    statuses = Counter()
    intents = Counter()
    for path in sorted(run.glob("round-*-players.json")):
        transcripts = json.loads(path.read_text(encoding="utf-8"))
        scores = {"fluency": 0, "humanlike": 0, "helpfulness": 0}
        count = 0
        turns = 0
        repeated_answers = 0
        round_statuses = Counter()
        for transcript in transcripts:
            previous_answer = None
            for turn in transcript:
                if previous_answer is not None and turn["answer"] == previous_answer:
                    repeated_answers += 1
                previous_answer = turn["answer"]
                turns += 1
                trace = turn["trace"]
                statuses[trace["status"]] += 1
                round_statuses[trace["status"]] += 1
                intents[trace["intent"] or "none"] += 1
                evaluation = turn.get("evaluation")
                if not isinstance(evaluation, dict):
                    continue
                count += 1
                for key in scores:
                    scores[key] += int(evaluation.get(key, 1))
                for issue in evaluation.get("issues", []):
                    issues[issue] += 1
        rounds.append({
            "round": len(rounds) + 1,
            "turns": turns,
            "evaluations": count,
            "consecutive_exact_repeats": repeated_answers,
            "repeat_rate": repeated_answers / turns if turns else 0,
            "statuses": dict(round_statuses),
            "averages": {key: value / count if count else 0 for key, value in scores.items()},
        })
    summaries = [json.loads(path.read_text(encoding="utf-8")) for path in sorted(run.glob("round-*-summary.json"))]
    report = {
        "run_dir": str(run),
        "rounds": rounds,
        "acceptance": {
            "accepted": sum(1 for summary in summaries if summary["accepted"]),
            "rejected": sum(1 for summary in summaries if not summary["accepted"]),
            "new_entries": sum(summary["new_entries"] for summary in summaries),
        },
        "statuses": statuses.most_common(),
        "intents": intents.most_common(),
        "top_issues": issues.most_common(30),
    }
    print(json.dumps(report, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
