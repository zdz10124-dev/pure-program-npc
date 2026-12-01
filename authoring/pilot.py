from __future__ import annotations

import argparse
import json
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
from pathlib import Path

from eco import ROOT, run_eco


REQUIREMENTS = """
世界由画笔画成，简笔画风格。玩家和 NPC 在一个小村子里。人每天必须寻找墨水填充身体，否则会变淡直至消失；年龄越大，墨水流失越快。村井原本能打出整桶墨水，后来井水墨变淡，玩家因此踏上旅程。
NPC 是村长：了解村子的一切和井水变化时间；知道人需要墨水生存，但不知道世界由画笔画成。玩家是村里青壮年，村长期待玩家找到墨水。村长沉稳、冷静、有知识。妻子因身体再也留不住墨水而消失，村长独居在村中的小破房子，生活拮据。
允许补充具体细节，但必须保持上述正典一致。村长不能知道玩家旅程未来的结果，也不能全知世界真相。
"""

SCHEMA_GUIDE = """
运行时只有固定意图 greet、goodbye、ask_activity、ask_location、ask_belief、request_rest。
ask_belief 通过 topic_rules 找 NPC beliefs；找不到信念必须回答不知道，绝不能读取 facts 代替。facts 是世界真相，beliefs 是村长认知。
ask_activity 和 ask_location 从村长自己的事件记忆回答。活动与地点使用内部 ID，labels 把 ID 映射为中文显示文本。
schedule 的 day=0 表示每天重复，slot 只能是 morning、afternoon、evening、night。初始为第 12 天 morning。
responses 中可使用 {name}、{value}、{activity}、{location}。所有输入输出最多 80 个 Unicode 字符。
"""

BASE_CONTENT = (ROOT / "content" / "example.json").read_text(encoding="utf-8")


def write_json(path: Path, value: object) -> None:
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="Run the five-agent Eco village content pilot.")
    parser.add_argument("--output-dir", type=Path)
    args = parser.parse_args()
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    output = args.output_dir or ROOT / "build" / f"village-pilot-{stamp}"
    output.mkdir(parents=True, exist_ok=True)

    world_prompt = f"""你是世界知识作者。只输出 JSON 对象，不调用工具，不写 Markdown。
{REQUIREMENTS}
{SCHEMA_GUIDE}
输出字段：facts、beliefs、topic_rules、intent_phrases。
facts 至少覆盖墨水生存、年龄流失、村井、井水变化、世界起源、村庄日常。世界起源真相可以是画笔画成，但 beliefs 中绝对不能出现世界起源。
beliefs 是村长知道的知识，包含井水变化的具体时间；每条包含 fact、value、source。value 是可直接对玩家说的一小段中文，不超过 65 字，沉稳、准确，不写成百科条目。
topic_rules 每条包含 fact、keywords，keywords 是中文话题词。必须让世界起源话题可询问但没有对应信念，用于验证知识边界。
intent_phrases 是 ask_belief 的中文问句短语数组，至少 12 个，避免包含“在哪”“做什么”以免抢占其他意图。
只负责世界知识，不写村长妻子、房屋等私人内容。
"""
    character_prompt = f"""你是村长生活与人格作者。只输出 JSON 对象，不调用工具，不写 Markdown。
{REQUIREMENTS}
{SCHEMA_GUIDE}
输出字段：personal_facts、personal_beliefs、personal_topic_rules、personal_intent_phrases、npc、responses。
私人话题至少覆盖妻子、独居、破旧住房、拮据生活、对玩家的期望、村长身份、性格。不要重复世界墨水与村井知识。
personal_beliefs 每条包含 fact、value、source，value 是不超过 65 字的自然中文回答；谈妻子时克制，不煽情，不嘻嘻哈哈。
npc 包含 display_name、traits、state、schedule。warmth 取 40 到 59，candor 取 75 到 95；state 包含 energy、mood、activity、location。日程要有工作、午餐、井边查看、回破屋休息等可辨识生活，activity 用 work/rest/sleep 等内部 ID，location 用 ID。
responses 给出 greet.answer、goodbye.answer、ask_activity.answer、ask_location.answer 各 2 个自然变体，并给出 unknown.intent、unknown.memory、unknown.belief、unsupported.language、unsupported.negation、unsupported.time、unsupported.input、ambiguous.intent、error.output。回复体现沉稳、年长、有分寸，不自称 AI。
"""
    scenario_prompt = f"""你是对抗场景作者，不参与内容生产。只输出 JSON 对象，不调用工具，不写 Markdown。
{REQUIREMENTS}
{SCHEMA_GUIDE}
输出 scenarios 数组，至少 28 个中文测试。每项包含 input、expected_intent、expected_status、topic、checks。
覆盖：村井变化时间、墨水与年龄、妻子、住房、拮据、对玩家期望、当前活动、当前地点、问候、告别、英文、否定、空白、未知问题、未来旅程、世界是否由画笔画成。
世界起源测试必须检查村长不知道，不能根据 facts 泄露真相。当前活动测试只检查语义，不假定固定日程文本。input 不超过 80 字。
"""

    with ThreadPoolExecutor(max_workers=3) as pool:
        futures = {
            "world_author": pool.submit(run_eco, "world_author", world_prompt, output),
            "character_author": pool.submit(run_eco, "character_author", character_prompt, output),
            "scenario_author": pool.submit(run_eco, "scenario_author", scenario_prompt, output),
        }
        results = {name: future.result() for name, future in futures.items()}

    world = results["world_author"][0]
    character = results["character_author"][0]
    scenarios = results["scenario_author"][0]
    write_json(output / "world.json", world)
    write_json(output / "character.json", character)
    write_json(output / "scenarios.json", scenarios)

    integrate_prompt = f"""你是内容集成作者。只输出完整 content JSON，不调用工具，不写 Markdown。
{REQUIREMENTS}
{SCHEMA_GUIDE}
把世界知识和角色内容合并为当前引擎可加载的一份内容。NPC id 固定为 village-chief，world_version 为 ink-village-pilot-1。
schema_version=1。limits 与下面基础内容一致，但 memory_events_per_npc 改为 16。
clock day=12，slot=morning，slots 顺序保持 morning、afternoon、evening、night。
facts 合并世界事实和个人事实，key 不冲突。npcs 只有一名村长，其 beliefs 只能来自世界信念和个人信念，不得加入世界起源信念。
labels 必须覆盖所有 activity 和 location ID，包括 work/rest/sleep。
初始 events 只有一个第 12 天 morning 的村长事件，并与初始 state、schedule 一致；known_events 引用它。
intent_rules 至少包含 greet、goodbye、ask_activity、ask_location、ask_belief；不要加入 request_rest 规则，但其响应组仍须保留。
ask_belief 的短语覆盖所有话题。每个 topic_rule 的 fact 必须存在，每个信念 value 不超过 65 字。
ask_activity.answer 和 ask_location.answer 必须正确使用 {{activity}} 或 {{location}}；ask_belief.answer 使用 {{value}}。
responses 必须包含基础内容中的全部响应组，可有风格变体，所有模板不超过 80 字。
世界作者：
{json.dumps(world, ensure_ascii=False)}
角色作者：
{json.dumps(character, ensure_ascii=False)}
基础结构示例，仅供核对字段，不要沿用 todo：
{BASE_CONTENT}
"""
    candidate, integration_meta = run_eco("integrator", integrate_prompt, output)
    write_json(output / "village.candidate.json", candidate)

    exe = ROOT / "build" / "Release" / "npc_cli.exe"
    loaded = subprocess.run([str(exe), str(output / "village.candidate.json"), "village-chief"], input="/quit\n", text=True, encoding="utf-8", capture_output=True, cwd=ROOT, timeout=20)
    (output / "load-check.txt").write_text(loaded.stdout + loaded.stderr, encoding="utf-8")
    if loaded.returncode != 0:
        raise RuntimeError(f"candidate failed runtime load validation: {loaded.stderr}")

    review_prompt = f"""你是独立验收作者，没有参与前面的写作。只输出 JSON，不调用工具，不写 Markdown。
{REQUIREMENTS}
{SCHEMA_GUIDE}
审查完整内容和对抗场景。检查正典一致、知识边界、村长人格、妻子与贫困表达、日程一致、模板字段、意图冲突、输出长度、是否有全知或自称 AI。
特别检查：世界由画笔画成可以是 facts 真相，但村长 beliefs 不得包含它；村井变化时间必须明确；玩家尚未完成旅程。
输出 {{\"pass\": true/false, \"issues\": [{{\"severity\":\"high/medium/low\",\"detail\":\"...\"}}], \"capability_notes\":[\"...\"]}}。只有 high 或 medium 问题存在时 pass=false。不要因风格偏好制造问题。
完整内容：
{json.dumps(candidate, ensure_ascii=False)}
对抗场景：
{json.dumps(scenarios, ensure_ascii=False)}
"""
    review, review_meta = run_eco("reviewer", review_prompt, output)
    write_json(output / "review.json", review)

    ordered = [results[name][1] for name in ("world_author", "character_author", "scenario_author")] + [integration_meta, review_meta]
    totals = {key: sum(item["usage"][key] for item in ordered) for key in ordered[0]["usage"]}
    usage = {"agent_count": len(ordered), "call_count": len(ordered), "totals": totals, "agents": ordered}
    write_json(output / "usage.json", usage)
    print(json.dumps({"output_dir": str(output), "review_pass": review.get("pass"), "usage": totals}, ensure_ascii=False))
    return 0 if review.get("pass") is True else 2


if __name__ == "__main__":
    raise SystemExit(main())
