from __future__ import annotations

import json
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent


def main() -> None:
    runs = sorted((ROOT / "build").glob("high-concurrency-*"), key=lambda path: path.stat().st_mtime)
    if not runs:
        raise SystemExit("no high-concurrency training run found")
    run = runs[-1]
    status = json.loads((run / "status.json").read_text(encoding="utf-8"))
    groups = {
        "cpp": [*(ROOT / "src").glob("*.cpp"), *(ROOT / "include").rglob("*.hpp")],
        "python": [*(ROOT / "authoring").glob("*.py"), *(ROOT / "training").glob("*.py")],
        "runtime_content": [ROOT / "content" / "village.json"],
    }
    status["run_dir"] = str(run)
    status["sizes"] = {
        name: {
            "lines": sum(len(path.read_text(encoding="utf-8").splitlines()) for path in paths),
            "bytes": sum(path.stat().st_size for path in paths),
        }
        for name, paths in groups.items()
    }
    print(json.dumps(status, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
