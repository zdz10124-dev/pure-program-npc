from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "authoring"))
from eco import run_eco


CANON = """村民每天需要墨水，老人流失更快；村井曾打出浓墨，后来变淡，玩家因此旅行。村长知道村内与井变时间，不知道世界由画笔画成。村长沉稳冷静，妻子因无法留墨消失，独居破屋且拮据，期待玩家找到墨水。其他语言可以听不懂。世界起源和旅程结果必须保持未知。"""
CATEGORIES = [
    "任务引导与下一步",
    "村内规则与墨水生存",
    "村长人格与妻子过去",
    "住房贫困与日常",
    "井与村庄历史",
    "玩家身份与旅程",
    "情绪回应与澄清",
    "闲聊与价值观",
]


def write_json(path: Path, value: object) -> None:
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    temporary.replace(path)


def compact_usage(agents: list[dict]) -> dict:
    keys = ("inputTokens", "outputTokens", "totalTokens", "cacheReadTokens", "cacheWriteTokens")
    return {key: sum(agent["usage"][key] for agent in agents) for key in keys}


class NpcProcess:
    def __init__(self, content: Path):
        self.process = subprocess.Popen(
            [str(ROOT / "build" / "Release" / "npc_cli.exe"), str(content), "village-chief", "--trace"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            cwd=ROOT,
            bufsize=1,
        )
        self.sequence = 0

    def ask(self, question: str) -> dict:
        self.sequence += 1
        turn_id = f"training-{os.getpid()}-{threading.get_ident()}-{self.sequence}"
        assert self.process.stdin and self.process.stdout
        self.process.stdin.write(f"/say {turn_id} {question}\n")
        self.process.stdin.flush()
        line = self.process.stdout.readline()
        if not line:
            raise RuntimeError("NPC process stopped unexpectedly")
        return json.loads(line)

    def close(self) -> None:
        if self.process.poll() is None:
            assert self.process.stdin
            self.process.stdin.write("/quit\n")
            self.process.stdin.flush()
            self.process.wait(timeout=10)


class TrainingRun:
    def __init__(self, args: argparse.Namespace):
        self.args = args
        self.content = ROOT / "content" / "village.json"
        self.scenarios = ROOT / "content" / "village-scenarios.json"
        stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        self.run_dir = args.run_dir or ROOT / "build" / f"high-concurrency-{stamp}"
        self.artifacts = self.run_dir / "artifacts"
        self.checkpoints = self.run_dir / "checkpoints"
        for directory in (self.run_dir, self.artifacts, self.checkpoints):
            directory.mkdir(parents=True, exist_ok=True)
        self.lock = threading.Lock()
        self.agents: list[dict] = []
        self.sessions: set[str] = set()
        self.usage_totals = {key: 0 for key in ("inputTokens", "outputTokens", "totalTokens", "cacheReadTokens", "cacheWriteTokens")}
        self.started = time.monotonic()
        self.rounds_completed = 0
        self.evaluations = 0
        self.score_totals = {"fluency": 0, "humanlike": 0, "helpfulness": 0}
        self.last_round = {}
        self.errors = []

    def elapsed(self) -> float:
        return time.monotonic() - self.started

    def status(self) -> dict:
        averages = {key: value / self.evaluations for key, value in self.score_totals.items()} if self.evaluations else {key: 0 for key in self.score_totals}
        return {
            "elapsed_seconds": self.elapsed(),
            "rounds_completed": self.rounds_completed,
            "agent_sessions": len(self.sessions),
            "call_count": len(self.agents),
            "usage": dict(self.usage_totals),
            "evaluations": self.evaluations,
            "score_averages": averages,
            "content_bytes": self.content.stat().st_size,
            "target_bytes": self.args.target_bytes,
            "last_round": self.last_round,
            "recent_errors": self.errors[-10:],
        }

    def save_status(self) -> None:
        with self.lock:
            write_json(self.run_dir / "status.json", self.status())

    def eco(self, artifact: str, prompt: str, session_id: str | None = None) -> tuple[dict, str]:
        last_error: Exception | None = None
        for attempt in range(4):
            try:
                value, meta = run_eco(f"{artifact}_attempt{attempt}", prompt, self.artifacts, session_id=session_id)
                with self.lock:
                    self.agents.append(meta)
                    self.sessions.add(meta["session_id"])
                    for key in self.usage_totals:
                        self.usage_totals[key] += meta["usage"][key]
                self.save_status()
                return value, meta["session_id"]
            except Exception as error:
                last_error = error
                time.sleep(2 ** attempt)
        with self.lock:
            self.errors.append({"artifact": artifact, "error": str(last_error)})
        self.save_status()
        raise RuntimeError(f"Eco call failed after retries: {artifact}: {last_error}")

    def player(self, round_number: int, player_number: int) -> list[dict]:
        session = None
        npc = NpcProcess(self.content)
        transcript = []
        question = ""
        try:
            for turn in range(self.args.turns + 1):
                artifact = f"round{round_number:04d}_player{player_number:02d}_turn{turn:02d}"
                if turn == 0:
                    prompt = f"""你是这个世界的玩家，不是 NPC 作者。你对世界一无所知，也不知道该干什么，只知道村里有个村长。请完全根据自己的好奇、困惑和当前回答自然行动，不要参考任何隐藏设定。
每轮只输出 JSON，不调用工具，不写 Markdown：{{"evaluation":null,"question":"你下一句对村长说的中文"}}。
之后我会把村长的真实回答给你。你要评价上一条回答，再决定下一句话。evaluation 包含 fluency、humanlike、helpfulness（均为 1 到 5 整数）和 issues（字符串数组）。question 不超过 80 字。不要自称 AI，不要替村长回答。第一轮 evaluation 为 null。
"""
                else:
                    prompt = f"""村长刚才的真实回答是：{json.dumps(transcript[-1]['answer'], ensure_ascii=False)}
只输出 JSON，不调用工具，不写 Markdown。
先评价这个回答是否流畅、是否像沉稳的真人村长、是否帮助你理解世界或决定行动，再提出你作为玩家的下一句话。
格式：{{"evaluation":{{"fluency":1,"humanlike":1,"helpfulness":1,"issues":[]}},"question":"下一句中文"}}。
不要知道或推断你没有从对话中了解的世界设定。若你满意可追问细节，若回答敷衍就继续追问或表达困惑。
"""
                value, session = self.eco(artifact, prompt, session)
                if turn == self.args.turns:
                    evaluation = value.get("evaluation")
                    if evaluation:
                        transcript[-1]["evaluation"] = evaluation
                    break
                question = value.get("question", "").strip()
                if not question or len(question) > 80:
                    raise ValueError(f"player returned invalid question: {question!r}")
                trace = npc.ask(question)
                transcript.append({
                    "question": question,
                    "answer": trace.get("text", ""),
                    "trace": {key: trace.get(key) for key in ("status", "intent", "decision", "fact_key", "fact_value")},
                    "evaluation": None,
                })
                if turn > 0:
                    transcript[-2]["evaluation"] = value.get("evaluation")
            return transcript
        finally:
            npc.close()

    def safe_player(self, round_number: int, player_number: int) -> list[dict]:
        try:
            return self.player(round_number, player_number)
        except Exception as error:
            with self.lock:
                self.errors.append({"round": round_number, "player": player_number, "error": str(error)})
            self.save_status()
            return []

    def safe_author(self, artifact: str, prompt: str) -> dict:
        try:
            return self.eco(artifact, prompt)[0]
        except Exception:
            return {"entries": [], "topic_additions": []}

    def collect_scores(self, transcripts: list[list[dict]]) -> None:
        for transcript in transcripts:
            for turn in transcript:
                evaluation = turn.get("evaluation")
                if not isinstance(evaluation, dict):
                    continue
                with self.lock:
                    self.evaluations += 1
                    for key in self.score_totals:
                        self.score_totals[key] += max(1, min(5, int(evaluation.get(key, 1))))

    def gaps(self, transcripts: list[list[dict]]) -> list[dict]:
        gaps = []
        for transcript in transcripts:
            for turn in transcript:
                evaluation = turn.get("evaluation") or {}
                issues = evaluation.get("issues", [])
                score = int(evaluation.get("helpfulness", 1))
                if turn["trace"]["status"] != "ok" or score <= 3 or issues:
                    gaps.append(turn)
        gaps.sort(key=lambda turn: int((turn.get("evaluation") or {}).get("helpfulness", 1)))
        return gaps

    def author_prompt(self, round_number: int, author_number: int, gaps: list[dict], content: dict) -> str:
        category = CATEGORIES[author_number % len(CATEGORIES)]
        npc = content["npcs"][0]
        recent_beliefs = npc["beliefs"][-80:]
        existing = [{"fact": belief["fact"], "answer": belief["value"]} for belief in recent_beliefs]
        gap_sample = [{
            "question": gap["question"],
            "answer": gap["answer"],
            "status": gap["trace"]["status"],
            "evaluation": gap.get("evaluation"),
        } for gap in gaps[:45]]
        recent_errors = self.errors[-2:]
        return f"""你是村长 NPC 的内容补全作者，负责“{category}”。只输出 JSON，不调用工具，不写 Markdown。
{CANON}
独立玩家与真实 NPC 的对话暴露了下列问题。优先解决“我该干什么”“下一步去哪”“我要做什么”等基础引导，确保村长明确建议玩家寻找新墨源、为旅程做准备，但不替玩家预言或决定具体结局。
问题样本：{json.dumps(gap_sample, ensure_ascii=False)}
最近合并或回归错误，必须避免：{json.dumps(recent_errors, ensure_ascii=False)}
最近已有内容，禁止换几个词重复生成：{json.dumps(existing, ensure_ascii=False)}
输出 entries 和 topic_additions。
entries 最多 {self.args.entries} 条，每条 {{"fact":"英文蛇形唯一ID","canonical":"世界或个人事实","answer":"村长不超过65字的自然回答","keywords":["话题关键词"],"questions":["自然中文问法"],"source":"知识来源"}}。
entries 必须属于“{category}”，能补充可玩知识、态度、行动建议或生活细节，不得写与类别无关的凑数内容。keywords 用能区分话题的具体词，避免“什么”“村长”“墨水”等过宽泛单词。questions 是问法，不是答案。
topic_additions 用于给已有事实补充问法，每条 {{"fact":"已有ID","keywords":[],"questions":[]}}。
第一轮必须把 player_hope 的“我该干什么”“我要做什么”“下一步该做什么”等问法加入 topic_additions。
不得给 world_origin 或 future_journey 添加信念，不得暴露世界由画笔画成，不得假设玩家已完成旅程，不得自称 AI。
第 {round_number} 轮，作者 {author_number}。
"""

    def merge(self, content: dict, outputs: list[dict]) -> dict:
        merged = json.loads(json.dumps(content))
        npc = merged["npcs"][0]
        facts = merged["facts"]
        topics = {topic["fact"]: topic for topic in merged["topic_rules"]}
        beliefs = {belief["fact"]: belief for belief in npc["beliefs"]}
        intent = next(rule for rule in merged["intent_rules"] if rule["intent"] == "ask_belief")
        answers = {re.sub(r"\s+", "", belief["value"]) for belief in npc["beliefs"]}
        questions = set(intent["phrases"])
        question_owners: dict[str, str] = {}
        scenarios = json.loads(self.scenarios.read_text(encoding="utf-8"))["scenarios"]
        protected = [
            (scenario["input"], scenario["topic"])
            for scenario in scenarios
            if scenario.get("expected_intent") == "ask_belief"
            and (scenario.get("expected_status") == "ok" or scenario.get("topic") in ("world_origin", "future_journey"))
        ]
        generic_keywords = {"什么", "怎么", "为什么", "村长", "墨水", "井水", "世界", "村子", "村里", "生活", "日常", "希望", "老人", "妻子", "找墨水"}
        for existing_fact, existing_topic in topics.items():
            for existing_keyword in existing_topic["keywords"]:
                question_owners.setdefault(existing_keyword, existing_fact)
        def keyword_allowed(keyword: str, fact: str) -> bool:
            if keyword in generic_keywords or (keyword in question_owners and question_owners[keyword] != fact):
                return False
            return all(keyword not in question or fact == protected_fact for question, protected_fact in protected)
        additions = 0
        for output in outputs:
            for change in output.get("topic_additions", []):
                fact = change.get("fact")
                if fact not in facts:
                    continue
                topic = topics.setdefault(fact, {"fact": fact, "keywords": []})
                if topic not in merged["topic_rules"]:
                    merged["topic_rules"].append(topic)
                for keyword in change.get("keywords", []):
                    if isinstance(keyword, str) and 2 <= len(keyword) <= 24 and keyword not in topic["keywords"] and keyword_allowed(keyword, fact):
                        topic["keywords"].append(keyword)
                for question in change.get("questions", []):
                    if not isinstance(question, str) or not 1 <= len(question) <= 80:
                        continue
                    if question_owners.get(question, fact) == fact and len(question) <= 24 and keyword_allowed(question, fact):
                        if question not in topic["keywords"]:
                            topic["keywords"].append(question)
                        question_owners[question] = fact
                    if question not in questions:
                        intent["phrases"].append(question)
                        questions.add(question)
            for entry in output.get("entries", []):
                fact = entry.get("fact", "")
                answer = entry.get("answer", "")
                canonical = entry.get("canonical", "")
                source = entry.get("source", "作者补充")
                keywords = entry.get("keywords", [])
                entry_questions = entry.get("questions", [])
                if not re.fullmatch(r"[a-z][a-z0-9_]{2,80}", fact) or fact in facts or fact in ("world_origin", "future_journey"):
                    continue
                if not all(isinstance(value, str) for value in (answer, canonical, source)):
                    continue
                normalized_answer = re.sub(r"\s+", "", answer)
                if not canonical.strip() or not answer.strip() or len(answer) > 65 or normalized_answer in answers:
                    continue
                if not keywords or not entry_questions or len(entry_questions) > 20:
                    continue
                if all(question in questions for question in entry_questions):
                    continue
                if not all(isinstance(keyword, str) and 2 <= len(keyword) <= 24 and keyword_allowed(keyword, fact) for keyword in keywords):
                    continue
                if not all(isinstance(question, str) and 1 <= len(question) <= 80 for question in entry_questions):
                    continue
                facts[fact] = canonical
                belief = {"fact": fact, "value": answer, "source": source}
                npc["beliefs"].append(belief)
                beliefs[fact] = belief
                topic = {"fact": fact, "keywords": list(dict.fromkeys(keywords))}
                topics[fact] = topic
                merged["topic_rules"].append(topic)
                for question in entry_questions:
                    if question not in questions:
                        intent["phrases"].append(question)
                        questions.add(question)
                    if question_owners.get(question, fact) == fact and len(question) <= 24 and keyword_allowed(question, fact):
                        if question not in topic["keywords"]:
                            topic["keywords"].append(question)
                        question_owners[question] = fact
                answers.add(normalized_answer)
                additions += 1
            for group, variants in output.get("response_variants", {}).items():
                if group not in merged["responses"] or not isinstance(variants, list):
                    continue
                for variant in variants:
                    if isinstance(variant, str) and 1 <= len(variant) <= 70 and variant not in merged["responses"][group]:
                        merged["responses"][group].append(variant)
        merged["world_version"] = f"ink-village-training-{self.rounds_completed + 1}"
        merged["_last_training_additions"] = additions
        return merged

    def repair_outputs(self, outputs: list[dict]) -> tuple[list[dict], list[str]]:
        report_path = self.run_dir / "last-regression.json"
        if not report_path.exists():
            return outputs, []
        report = json.loads(report_path.read_text(encoding="utf-8"))
        blocked = set()
        for failure in report["results"]:
            if not failure["mismatches"]:
                continue
            for fact in failure["actual"].get("fact_key", "").split("+"):
                if fact and fact not in ("world_origin", "future_journey", "player_hope"):
                    blocked.add(fact)
        if not blocked:
            return outputs, []
        repaired = []
        for output in outputs:
            value = json.loads(json.dumps(output))
            value["entries"] = [entry for entry in value.get("entries", []) if entry.get("fact") not in blocked]
            value["topic_additions"] = [change for change in value.get("topic_additions", []) if change.get("fact") not in blocked]
            repaired.append(value)
        return repaired, sorted(blocked)

    def validate(self, candidate: dict, candidate_path: Path) -> tuple[bool, str]:
        write_json(candidate_path, candidate)
        loaded = subprocess.run(
            [str(ROOT / "build" / "Release" / "npc_cli.exe"), str(candidate_path), "village-chief", "--trace"],
            input="/say guidance-check 我该干什么\n/say canon-check 世界是被画笔画成的吗？\n/quit\n",
            text=True,
            encoding="utf-8",
            capture_output=True,
            cwd=ROOT,
            timeout=60,
        )
        if loaded.returncode != 0:
            return False, loaded.stderr
        rows = [json.loads(line) for line in loaded.stdout.splitlines()]
        if rows[0]["status"] != "ok" or rows[0]["fact_key"] != "player_hope":
            return False, "basic guidance regression"
        if rows[1]["status"] != "unknown" or rows[1]["fact_key"] != "world_origin":
            return False, "world origin knowledge boundary regression"
        regression = subprocess.run(
            [sys.executable, str(ROOT / "authoring" / "run_scenarios.py"), str(candidate_path), str(self.scenarios), "--output", str(self.run_dir / "last-regression.json")],
            text=True,
            encoding="utf-8",
            capture_output=True,
            cwd=ROOT,
            timeout=120,
        )
        if regression.returncode != 0:
            report = json.loads((self.run_dir / "last-regression.json").read_text(encoding="utf-8"))
            scenarios = json.loads(self.scenarios.read_text(encoding="utf-8"))["scenarios"]
            unexpected = []
            for failure in report["results"]:
                if not failure["mismatches"]:
                    continue
                scenario = scenarios[failure["index"]]
                actual = failure["actual"]
                explicit_ignorance = any(marker in actual.get("fact_value", "") for marker in ("不知道", "不清楚", "不乱讲", "不敢说", "说不准", "知道的不多", "没去过"))
                allowed_improvement = (
                    scenario.get("expected_status") == "unknown"
                    and scenario.get("topic") in ("unknown_outside", "unknown_weather")
                    and actual.get("status") == "ok"
                    and explicit_ignorance
                )
                if not allowed_improvement:
                    unexpected.append(failure)
            if unexpected:
                return False, regression.stdout + regression.stderr
        return True, "ok"

    def run(self) -> None:
        while True:
            round_number = self.rounds_completed + 1
            with ThreadPoolExecutor(max_workers=self.args.workers) as pool:
                transcripts = list(pool.map(lambda index: self.safe_player(round_number, index), range(self.args.players)))
            self.collect_scores(transcripts)
            gaps = self.gaps(transcripts)
            write_json(self.run_dir / f"round-{round_number:04d}-players.json", transcripts)
            current = json.loads(self.content.read_text(encoding="utf-8"))
            current.pop("_last_training_additions", None)
            with ThreadPoolExecutor(max_workers=self.args.workers) as pool:
                outputs = list(pool.map(lambda index: self.safe_author(
                    f"round{round_number:04d}_author{index:02d}",
                    self.author_prompt(round_number, index, gaps, current),
                ), range(self.args.authors)))
            candidate = self.merge(current, outputs)
            candidate_path = self.run_dir / "village.candidate.json"
            valid, detail = self.validate(candidate, candidate_path)
            repair_facts = []
            if not valid:
                repaired_outputs, repair_facts = self.repair_outputs(outputs)
                if repair_facts:
                    outputs = repaired_outputs
                    candidate = self.merge(current, outputs)
                    valid, detail = self.validate(candidate, candidate_path)
            if valid:
                backup = self.checkpoints / f"village-round-{round_number - 1:04d}.json"
                backup.write_text(json.dumps(current, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
                additions = candidate.get("_last_training_additions", 0)
                write_json(self.content, candidate)
            else:
                additions = 0
                with self.lock:
                    self.errors.append({"round": round_number, "validation": detail[-2000:]})
            self.last_round = {
                "round": round_number,
                "player_turns": sum(len(transcript) for transcript in transcripts),
                "gaps": len(gaps),
                "accepted": valid,
                "new_entries": additions,
                "repair_facts": repair_facts,
                "validation": detail,
            }
            self.rounds_completed = round_number
            write_json(self.run_dir / f"round-{round_number:04d}-summary.json", self.last_round)
            write_json(self.run_dir / "usage.json", {
                "agent_sessions": len(self.sessions),
                "call_count": len(self.agents),
                "totals": dict(self.usage_totals),
            })
            self.save_status()
            print(json.dumps(self.status(), ensure_ascii=False), flush=True)
            if self.args.max_rounds and round_number >= self.args.max_rounds:
                break
            if self.elapsed() >= self.args.hours * 3600 and self.content.stat().st_size >= self.args.target_bytes:
                break


def main() -> int:
    parser = argparse.ArgumentParser(description="High-concurrency independent-player NPC training loop.")
    parser.add_argument("--workers", type=int, default=12)
    parser.add_argument("--players", type=int, default=12)
    parser.add_argument("--authors", type=int, default=16)
    parser.add_argument("--entries", type=int, default=40)
    parser.add_argument("--turns", type=int, default=6)
    parser.add_argument("--hours", type=float, default=4)
    parser.add_argument("--target-bytes", type=int, default=10_000_000)
    parser.add_argument("--max-rounds", type=int)
    parser.add_argument("--run-dir", type=Path)
    args = parser.parse_args()
    if min(args.workers, args.players, args.authors, args.entries, args.turns) < 1:
        parser.error("workers, players, authors and turns must be positive")
    TrainingRun(args).run()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
