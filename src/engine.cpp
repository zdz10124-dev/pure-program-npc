#include "npc/engine.hpp"

#include "npc/json.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <fstream>
#include <filesystem>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace npc {
namespace {

using json::Value;

std::filesystem::path utf8_path(std::string_view path) {
    const auto* data = reinterpret_cast<const char8_t*>(path.data());
    return std::filesystem::path(std::u8string_view(data, path.size()));
}

struct Utf8 {
    std::vector<unsigned> codepoints;
};

Utf8 decode_utf8(std::string_view input) {
    Utf8 result;
    for (std::size_t i = 0; i < input.size();) {
        const unsigned char first = static_cast<unsigned char>(input[i]);
        if (first <= 0x7f) {
            result.codepoints.push_back(first);
            ++i;
            continue;
        }
        int length = 0;
        unsigned value = 0;
        unsigned minimum = 0;
        if (first >= 0xc2 && first <= 0xdf) {
            length = 2;
            value = first & 0x1f;
            minimum = 0x80;
        } else if (first >= 0xe0 && first <= 0xef) {
            length = 3;
            value = first & 0x0f;
            minimum = 0x800;
        } else if (first >= 0xf0 && first <= 0xf4) {
            length = 4;
            value = first & 0x07;
            minimum = 0x10000;
        } else {
            throw std::runtime_error("input is not valid UTF-8");
        }
        if (i + static_cast<std::size_t>(length) > input.size()) throw std::runtime_error("truncated UTF-8 sequence");
        for (int j = 1; j < length; ++j) {
            const unsigned char next = static_cast<unsigned char>(input[i + static_cast<std::size_t>(j)]);
            if ((next & 0xc0) != 0x80) throw std::runtime_error("invalid UTF-8 continuation byte");
            value = (value << 6) | (next & 0x3f);
        }
        if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) {
            throw std::runtime_error("invalid UTF-8 codepoint");
        }
        result.codepoints.push_back(value);
        i += static_cast<std::size_t>(length);
    }
    return result;
}

std::size_t codepoint_count(const std::string& input) {
    return decode_utf8(input).codepoints.size();
}

bool contains_unsupported_language(const std::string& input) {
    for (const unsigned cp : decode_utf8(input).codepoints) {
        if ((cp >= 0x0041 && cp <= 0x005a) || (cp >= 0x0061 && cp <= 0x007a) ||
            (cp >= 0x0370 && cp <= 0x052f) || (cp >= 0x3040 && cp <= 0x30ff) ||
            (cp >= 0xac00 && cp <= 0xd7af) || (cp >= 0x0600 && cp <= 0x06ff)) {
            return true;
        }
    }
    return false;
}

std::string normalize(std::string_view input) {
    std::string output;
    output.reserve(input.size());
    for (const char ch : input) {
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') output.push_back(ch);
    }
    const std::vector<std::string> punctuation = {"？", "！", "。", "，", "；", "、", "?", "!", ".", ",", ";"};
    for (const auto& mark : punctuation) {
        std::size_t position = 0;
        while ((position = output.find(mark, position)) != std::string::npos) output.erase(position, mark.size());
    }
    return output;
}

bool contains(const std::string& text, const std::string& phrase) {
    return text.find(phrase) != std::string::npos;
}

bool contains_negation(const std::string& text) {
    if (contains(text, "不要") || contains(text, "别")) return true;
    std::size_t position = 0;
    while ((position = text.find("不是", position)) != std::string::npos) {
        if (position < 3 || text.substr(position - 3, 3) != "是") return true;
        position += 3;
    }
    return false;
}

bool looks_like_question(const std::string& text) {
    if (contains(text, "？") || contains(text, "?")) return true;
    const std::vector<std::string> markers = {"吗", "什么", "为什么", "为何", "怎么", "怎样", "哪", "何时", "是否", "能否", "能不能", "有没有"};
    return std::any_of(markers.begin(), markers.end(), [&](const std::string& marker) { return contains(text, marker); });
}

std::string read_file(const std::string& path) {
    std::ifstream input(utf8_path(path), std::ios::binary);
    if (!input) throw std::runtime_error("cannot open file: " + path);
    std::ostringstream buffer;
    buffer << input.rdbuf();
    if (!input.good() && !input.eof()) throw std::runtime_error("cannot read file: " + path);
    return buffer.str();
}

const Value::Object& object_at(const Value& value, const std::string& context) {
    if (!value.is_object()) throw std::runtime_error(context + " must be an object");
    return value.as_object();
}

const Value::Array& array_at(const Value& value, const std::string& context) {
    if (!value.is_array()) throw std::runtime_error(context + " must be an array");
    return value.as_array();
}

const Value& required(const Value& value, const std::string& key, const std::string& context) {
    const Value* found = value.find(key);
    if (!found) throw std::runtime_error(context + " is missing required field '" + key + "'");
    return *found;
}

std::string string_at(const Value& value, const std::string& key, const std::string& context) {
    const Value& found = required(value, key, context);
    if (!found.is_string()) throw std::runtime_error(context + "." + key + " must be a string");
    return found.as_string();
}

int int_at(const Value& value, const std::string& key, const std::string& context) {
    const Value& found = required(value, key, context);
    if (!found.is_number() || !std::isfinite(found.as_number()) || std::floor(found.as_number()) != found.as_number() ||
        found.as_number() < static_cast<double>(std::numeric_limits<int>::min()) ||
        found.as_number() > static_cast<double>(std::numeric_limits<int>::max())) {
        throw std::runtime_error(context + "." + key + " must be an integer");
    }
    return static_cast<int>(found.as_number());
}

int bounded_int(const Value& value, const std::string& key, const std::string& context, int minimum, int maximum) {
    const int result = int_at(value, key, context);
    if (result < minimum || result > maximum) {
        throw std::runtime_error(context + "." + key + " is outside its allowed range");
    }
    return result;
}

std::vector<std::string> string_array(const Value& value, const std::string& key, const std::string& context) {
    const auto& items = array_at(required(value, key, context), context + "." + key);
    std::vector<std::string> result;
    for (const auto& item : items) {
        if (!item.is_string() || item.as_string().empty()) throw std::runtime_error(context + "." + key + " contains an invalid string");
        result.push_back(item.as_string());
    }
    return result;
}

struct Limits {
    int input_codepoints = 80;
    int output_codepoints = 80;
    int memory_events_per_npc = 8;
    int world_events = 128;
    int recent_turns = 32;
};

struct Event {
    std::string id;
    std::string npc_id;
    int day = 0;
    std::string slot;
    std::string activity;
    std::string location;
    std::string reason;
};

struct ScheduleEntry {
    int day = 0;
    std::string slot;
    std::string activity;
    std::string location;
    int priority = 0;
};

struct Belief {
    std::string fact;
    std::string value;
    std::string source;
    int acquired_day = 0;
};

struct NpcContent {
    std::string id;
    std::string display_name;
    int warmth = 50;
    int candor = 50;
    int initial_energy = 50;
    int initial_mood = 50;
    std::string initial_activity;
    std::string initial_location;
    std::vector<std::string> known_events;
    std::vector<Belief> beliefs;
    std::vector<ScheduleEntry> schedule;
};

struct IntentRule {
    std::string intent;
    std::vector<std::string> phrases;
};

struct TopicRule {
    std::string fact;
    std::vector<std::string> keywords;
};

struct Content {
    std::string world_version;
    Limits limits;
    int initial_day = 1;
    std::string initial_slot;
    std::vector<std::string> slots;
    std::map<std::string, std::string> facts;
    std::map<std::string, std::string> labels;
    std::vector<Event> initial_events;
    std::vector<IntentRule> intent_rules;
    std::vector<TopicRule> topic_rules;
    std::vector<NpcContent> npcs;
    std::map<std::string, std::vector<std::string>> responses;
};

struct NpcState {
    std::string id;
    int energy = 50;
    int mood = 50;
    std::string activity;
    std::string location;
    std::vector<Belief> beliefs;
    std::deque<Event> memory;
    std::string last_intent;
    std::string last_fact;
};

struct CachedTurn {
    std::string turn_id;
    std::string npc_id;
    std::string input;
    TurnResult result;
};

struct State {
    int day = 1;
    std::string slot;
    long long next_event = 1;
    std::deque<Event> world_events;
    std::vector<NpcState> npcs;
    std::deque<CachedTurn> recent_turns;
};

Event parse_event(const Value& value, const std::string& context) {
    object_at(value, context);
    Event event;
    event.id = string_at(value, "id", context);
    event.npc_id = string_at(value, "npc_id", context);
    event.day = bounded_int(value, "day", context, 1, 1000000000);
    event.slot = string_at(value, "slot", context);
    event.activity = string_at(value, "activity", context);
    event.location = string_at(value, "location", context);
    event.reason = string_at(value, "reason", context);
    if (event.id.empty() || event.npc_id.empty() || event.slot.empty() || event.activity.empty() || event.location.empty()) {
        throw std::runtime_error(context + " contains an empty identifier");
    }
    return event;
}

Belief parse_belief(const Value& value, const std::string& context) {
    object_at(value, context);
    Belief belief;
    belief.fact = string_at(value, "fact", context);
    belief.value = string_at(value, "value", context);
    belief.source = string_at(value, "source", context);
    if (belief.fact.empty() || belief.source.empty()) throw std::runtime_error(context + " contains an empty field");
    return belief;
}

Content parse_content(const std::string& path) {
    const Value root = Value::parse(read_file(path));
    object_at(root, "content");
    if (int_at(root, "schema_version", "content") != 1) throw std::runtime_error("unsupported content schema version");

    Content content;
    content.world_version = string_at(root, "world_version", "content");
    if (content.world_version.empty()) throw std::runtime_error("world_version cannot be empty");

    const Value& limits = required(root, "limits", "content");
    content.limits.input_codepoints = bounded_int(limits, "input_codepoints", "limits", 1, 4096);
    content.limits.output_codepoints = bounded_int(limits, "output_codepoints", "limits", 1, 4096);
    content.limits.memory_events_per_npc = bounded_int(limits, "memory_events_per_npc", "limits", 1, 1024);
    content.limits.world_events = bounded_int(limits, "world_events", "limits", 1, 100000);
    content.limits.recent_turns = bounded_int(limits, "recent_turns", "limits", 1, 100000);

    const Value& clock = required(root, "clock", "content");
    content.initial_day = bounded_int(clock, "day", "clock", 1, 1000000000);
    content.initial_slot = string_at(clock, "slot", "clock");
    content.slots = string_array(clock, "slots", "clock");
    if (content.slots.empty()) throw std::runtime_error("clock.slots cannot be empty");
    if (std::set<std::string>(content.slots.begin(), content.slots.end()).size() != content.slots.size()) {
        throw std::runtime_error("clock.slots contains duplicates");
    }
    if (std::find(content.slots.begin(), content.slots.end(), content.initial_slot) == content.slots.end()) {
        throw std::runtime_error("clock.slot is not present in clock.slots");
    }

    for (const auto& [key, value] : object_at(required(root, "facts", "content"), "content.facts")) {
        if (!value.is_string() || key.empty()) throw std::runtime_error("content.facts contains an invalid fact");
        content.facts.emplace(key, value.as_string());
    }
    if (const Value* labels = root.find("labels")) {
        for (const auto& [key, value] : object_at(*labels, "content.labels")) {
            if (!value.is_string() || key.empty() || value.as_string().empty()) {
                throw std::runtime_error("content.labels contains an invalid label");
            }
            content.labels.emplace(key, value.as_string());
        }
    }

    std::set<std::string> event_ids;
    for (const auto& item : array_at(required(root, "events", "content"), "content.events")) {
        Event event = parse_event(item, "content.events");
        if (std::find(content.slots.begin(), content.slots.end(), event.slot) == content.slots.end()) {
            throw std::runtime_error("event " + event.id + " has an unknown slot");
        }
        if (!event_ids.insert(event.id).second) throw std::runtime_error("duplicate event id: " + event.id);
        content.initial_events.push_back(std::move(event));
    }
    if (content.initial_events.size() > static_cast<std::size_t>(content.limits.world_events)) {
        throw std::runtime_error("initial events exceed the world event budget");
    }

    const std::set<std::string> supported_intents = {
        "greet", "ask_activity", "ask_location", "ask_belief", "request_rest", "goodbye"
    };
    for (const auto& item : array_at(required(root, "intent_rules", "content"), "content.intent_rules")) {
        object_at(item, "intent_rule");
        IntentRule rule;
        rule.intent = string_at(item, "intent", "intent_rule");
        rule.phrases = string_array(item, "phrases", "intent_rule");
        for (auto& phrase : rule.phrases) phrase = normalize(phrase);
        if (!supported_intents.contains(rule.intent) || rule.phrases.empty()) {
            throw std::runtime_error("invalid or unsupported intent rule: " + rule.intent);
        }
        for (const auto& phrase : rule.phrases) codepoint_count(phrase);
        content.intent_rules.push_back(std::move(rule));
    }

    for (const auto& item : array_at(required(root, "topic_rules", "content"), "content.topic_rules")) {
        object_at(item, "topic_rule");
        TopicRule rule;
        rule.fact = string_at(item, "fact", "topic_rule");
        rule.keywords = string_array(item, "keywords", "topic_rule");
        for (auto& keyword : rule.keywords) keyword = normalize(keyword);
        if (!content.facts.contains(rule.fact) || rule.keywords.empty()) throw std::runtime_error("invalid topic rule");
        content.topic_rules.push_back(std::move(rule));
    }

    std::set<std::string> npc_ids;
    for (const auto& item : array_at(required(root, "npcs", "content"), "content.npcs")) {
        object_at(item, "npc");
        NpcContent npc;
        npc.id = string_at(item, "id", "npc");
        npc.display_name = string_at(item, "display_name", "npc");
        if (npc.id.empty() || !npc_ids.insert(npc.id).second) throw std::runtime_error("duplicate or empty NPC id");
        const Value& traits = required(item, "traits", "npc " + npc.id);
        npc.warmth = bounded_int(traits, "warmth", "npc traits", 0, 100);
        npc.candor = bounded_int(traits, "candor", "npc traits", 0, 100);
        const Value& initial = required(item, "state", "npc " + npc.id);
        npc.initial_energy = bounded_int(initial, "energy", "npc state", 0, 100);
        npc.initial_mood = bounded_int(initial, "mood", "npc state", 0, 100);
        npc.initial_activity = string_at(initial, "activity", "npc state");
        npc.initial_location = string_at(initial, "location", "npc state");
        npc.known_events = string_array(item, "known_events", "npc " + npc.id);

        for (const auto& belief_value : array_at(required(item, "beliefs", "npc " + npc.id), "npc.beliefs")) {
            Belief belief = parse_belief(belief_value, "npc.beliefs");
            if (!content.facts.contains(belief.fact)) throw std::runtime_error("belief references an unknown fact");
            belief.acquired_day = content.initial_day;
            npc.beliefs.push_back(std::move(belief));
        }

        std::set<std::string> schedule_keys;
        for (const auto& schedule_value : array_at(required(item, "schedule", "npc " + npc.id), "npc.schedule")) {
            object_at(schedule_value, "schedule_entry");
            ScheduleEntry entry;
            entry.day = bounded_int(schedule_value, "day", "schedule_entry", 0, 1000000000);
            entry.slot = string_at(schedule_value, "slot", "schedule_entry");
            entry.activity = string_at(schedule_value, "activity", "schedule_entry");
            entry.location = string_at(schedule_value, "location", "schedule_entry");
            entry.priority = bounded_int(schedule_value, "priority", "schedule_entry", -1000, 1000);
            if (std::find(content.slots.begin(), content.slots.end(), entry.slot) == content.slots.end()) {
                throw std::runtime_error("schedule contains an unknown slot");
            }
            if (!schedule_keys.insert(std::to_string(entry.day) + ":" + entry.slot).second) {
                throw std::runtime_error("schedule contains a duplicate day and slot");
            }
            npc.schedule.push_back(std::move(entry));
        }

        for (const auto& known : npc.known_events) {
            const auto found = std::find_if(content.initial_events.begin(), content.initial_events.end(), [&](const Event& event) {
                return event.id == known;
            });
            if (found == content.initial_events.end() || found->npc_id != npc.id) {
                throw std::runtime_error("NPC " + npc.id + " has an invalid known event reference");
            }
        }
        content.npcs.push_back(std::move(npc));
    }

    for (const auto& event : content.initial_events) {
        if (!npc_ids.contains(event.npc_id)) throw std::runtime_error("event references an unknown NPC");
    }

    for (const auto& [key, value] : object_at(required(root, "responses", "content"), "content.responses")) {
        if (key.empty() || !value.is_array() || value.as_array().empty()) throw std::runtime_error("invalid response template group: " + key);
        std::vector<std::string> templates;
        for (const auto& item : value.as_array()) {
            if (!item.is_string() || item.as_string().empty()) throw std::runtime_error("empty response template in " + key);
            if (codepoint_count(item.as_string()) > static_cast<std::size_t>(content.limits.output_codepoints)) {
                throw std::runtime_error("response template exceeds output limit: " + key);
            }
            templates.push_back(item.as_string());
        }
        content.responses.emplace(key, std::move(templates));
    }

    const std::vector<std::string> required_responses = {
        "greet.answer", "goodbye.answer", "ask_activity.answer", "ask_location.answer", "ask_belief.answer",
        "request_rest.accept", "request_rest.refuse", "request_rest.already_rest", "unknown.intent",
        "unknown.memory", "unknown.belief", "unsupported.language", "unsupported.negation", "unsupported.time",
        "unsupported.input", "ambiguous.intent", "error.output"
    };
    for (const auto& key : required_responses) {
        if (!content.responses.contains(key)) throw std::runtime_error("missing response template group: " + key);
    }
    return content;
}

State initial_state(const Content& content) {
    State state;
    state.day = content.initial_day;
    state.slot = content.initial_slot;
    state.world_events.assign(content.initial_events.begin(), content.initial_events.end());
    for (const auto& npc : content.npcs) {
        NpcState current;
        current.id = npc.id;
        current.energy = npc.initial_energy;
        current.mood = npc.initial_mood;
        current.activity = npc.initial_activity;
        current.location = npc.initial_location;
        current.beliefs = npc.beliefs;
        for (const auto& known : npc.known_events) {
            const auto found = std::find_if(content.initial_events.begin(), content.initial_events.end(), [&](const Event& event) {
                return event.id == known;
            });
            current.memory.push_back(*found);
            if (current.memory.size() > static_cast<std::size_t>(content.limits.memory_events_per_npc)) current.memory.pop_front();
        }
        state.npcs.push_back(std::move(current));
    }
    return state;
}

NpcState& npc_at(State& state, const std::string& id) {
    const auto found = std::find_if(state.npcs.begin(), state.npcs.end(), [&](const NpcState& npc) { return npc.id == id; });
    if (found == state.npcs.end()) throw std::runtime_error("unknown NPC id: " + id);
    return *found;
}

const NpcState& npc_at(const State& state, const std::string& id) {
    const auto found = std::find_if(state.npcs.begin(), state.npcs.end(), [&](const NpcState& npc) { return npc.id == id; });
    if (found == state.npcs.end()) throw std::runtime_error("unknown NPC id: " + id);
    return *found;
}

const NpcContent& npc_content(const Content& content, const std::string& id) {
    const auto found = std::find_if(content.npcs.begin(), content.npcs.end(), [&](const NpcContent& npc) { return npc.id == id; });
    if (found == content.npcs.end()) throw std::runtime_error("unknown NPC content id: " + id);
    return *found;
}

void remember(State& state, const Content& content, const Event& event) {
    state.world_events.push_back(event);
    while (state.world_events.size() > static_cast<std::size_t>(content.limits.world_events)) state.world_events.pop_front();
    auto& npc = npc_at(state, event.npc_id);
    const auto duplicate = std::find_if(npc.memory.begin(), npc.memory.end(), [&](const Event& existing) { return existing.id == event.id; });
    if (duplicate == npc.memory.end()) npc.memory.push_back(event);
    while (npc.memory.size() > static_cast<std::size_t>(content.limits.memory_events_per_npc)) npc.memory.pop_front();
}

std::string replace_all(std::string text, const std::string& key, const std::string& value) {
    std::size_t position = 0;
    while ((position = text.find(key, position)) != std::string::npos) {
        text.replace(position, key.size(), value);
        position += value.size();
    }
    return text;
}

std::size_t stable_hash(const std::string& input) {
    std::size_t hash = sizeof(std::size_t) == 8 ? static_cast<std::size_t>(1469598103934665603ULL) : static_cast<std::size_t>(2166136261U);
    for (const unsigned char ch : input) {
        hash ^= ch;
        hash *= sizeof(std::size_t) == 8 ? static_cast<std::size_t>(1099511628211ULL) : static_cast<std::size_t>(16777619U);
    }
    return hash;
}

std::vector<std::string> split_clauses(const std::string& input) {
    const std::vector<std::string> separators = {"？", "?", "！", "!", "。", "；", ";", "，", ","};
    std::vector<std::string> clauses;
    std::string current;
    for (std::size_t i = 0; i < input.size();) {
        bool separated = false;
        for (const auto& separator : separators) {
            if (input.compare(i, separator.size(), separator) != 0) continue;
            std::string clause = normalize(current);
            if (!clause.empty()) clauses.push_back(std::move(clause));
            current.clear();
            i += separator.size();
            separated = true;
            break;
        }
        if (!separated) current.push_back(input[i++]);
    }
    std::string clause = normalize(current);
    if (!clause.empty()) clauses.push_back(std::move(clause));
    return clauses;
}

std::string best_fact(const Content& content, const std::string& text) {
    std::string fact;
    int best_score = 0;
    int best_matches = 0;
    bool best_exact = false;
    bool tied = false;
    for (const auto& topic : content.topic_rules) {
        int score = 0;
        int matches = 0;
        bool exact = false;
        for (const auto& keyword : topic.keywords) {
            if (!contains(text, keyword)) continue;
            ++matches;
            exact = exact || text == keyword;
            score = std::max(score, static_cast<int>(codepoint_count(keyword)));
        }
        if (score == 0) continue;
        const bool better = (exact && !best_exact) ||
            (exact == best_exact && (score > best_score || (score == best_score && matches > best_matches)));
        if (better) {
            fact = topic.fact;
            best_score = score;
            best_matches = matches;
            best_exact = exact;
            tied = false;
        } else if (exact == best_exact && score == best_score && matches == best_matches && fact != topic.fact) {
            tied = true;
        }
    }
    return tied ? std::string() : fact;
}

std::string join_values(const std::string& first, const std::string& second) {
    std::string prefix = first;
    if (prefix.ends_with("。") || prefix.ends_with(".")) prefix.erase(prefix.size() - (prefix.ends_with("。") ? 3 : 1));
    return prefix + "；" + second;
}

bool answer_clauses(const Content& content, const NpcState& npc, const std::string& input, TurnResult& result) {
    const auto clauses = split_clauses(input);
    if (clauses.size() < 2) return false;
    std::vector<const Belief*> selected;
    for (const auto& clause : clauses) {
        const std::string fact = best_fact(content, clause);
        if (fact.empty() || fact == "world_origin" || fact == "future_journey") return false;
        if (std::any_of(selected.begin(), selected.end(), [&](const Belief* belief) { return belief->fact == fact; })) continue;
        const auto found = std::find_if(npc.beliefs.begin(), npc.beliefs.end(), [&](const Belief& belief) { return belief.fact == fact; });
        if (found == npc.beliefs.end()) return false;
        selected.push_back(&*found);
        if (selected.size() == 2) break;
    }
    if (selected.size() < 2) return false;
    const std::string value = join_values(selected[0]->value, selected[1]->value);
    if (codepoint_count(value) > 60) return false;
    result.fact_key = selected[0]->fact + "+" + selected[1]->fact;
    result.fact_value = value;
    result.knowledge_source = selected[0]->source + "+" + selected[1]->source;
    return true;
}

std::string label(const Content& content, const std::string& id) {
    const auto found = content.labels.find(id);
    return found == content.labels.end() ? id : found->second;
}

std::string render(const Content& content, const NpcContent& npc, const TurnResult& frame, const std::string& base_key) {
    std::string key = base_key;
    const std::string style = npc.warmth >= 60 ? "warm" : npc.warmth < 40 ? "reserved" : "neutral";
    if (content.responses.contains(base_key + "." + style)) key = base_key + "." + style;
    const auto found = content.responses.find(key);
    if (found == content.responses.end()) throw std::runtime_error("missing response template group: " + key);
    const auto& templates = found->second;
    const bool uncertain = frame.fact_value.find("不知道") != std::string::npos || frame.fact_value.find("不清楚") != std::string::npos ||
        frame.fact_value.find("说不准") != std::string::npos || frame.fact_value.find("不能乱讲") != std::string::npos ||
        frame.fact_value.find("没个准话") != std::string::npos;
    const bool plain = frame.fact_key.find('+') != std::string::npos || (base_key == "ask_belief.answer" && uncertain);
    const auto plain_template = std::find(templates.begin(), templates.end(), "{value}");
    std::string text = plain && plain_template != templates.end()
        ? *plain_template
        : templates[stable_hash(frame.turn_id + frame.intent + frame.decision) % templates.size()];
    text = replace_all(std::move(text), "{name}", npc.display_name);
    text = replace_all(std::move(text), "{value}", frame.fact_value);
    text = replace_all(std::move(text), "{activity}", label(content, frame.activity));
    text = replace_all(std::move(text), "{location}", label(content, frame.location));
    if (codepoint_count(text) > static_cast<std::size_t>(content.limits.output_codepoints)) {
        const auto& fallback = content.responses.at("error.output");
        return fallback[stable_hash(frame.turn_id + "error.output") % fallback.size()];
    }
    return text;
}

Value event_to_json(const Event& event) {
    return Value(Value::Object{
        {"id", Value(event.id)}, {"npc_id", Value(event.npc_id)}, {"day", Value(event.day)},
        {"slot", Value(event.slot)}, {"activity", Value(event.activity)}, {"location", Value(event.location)},
        {"reason", Value(event.reason)}
    });
}

Value belief_to_json(const Belief& belief) {
    return Value(Value::Object{
        {"fact", Value(belief.fact)}, {"value", Value(belief.value)}, {"source", Value(belief.source)},
        {"acquired_day", Value(belief.acquired_day)}
    });
}

Value result_to_value(const TurnResult& result) {
    return Value(Value::Object{
        {"status", Value(result.status)}, {"text", Value(result.text)}, {"turn_id", Value(result.turn_id)},
        {"npc_id", Value(result.npc_id)}, {"intent", Value(result.intent)}, {"decision", Value(result.decision)},
        {"fact_key", Value(result.fact_key)}, {"fact_value", Value(result.fact_value)},
        {"knowledge_source", Value(result.knowledge_source)}, {"activity", Value(result.activity)},
        {"location", Value(result.location)}, {"day", Value(result.day)}, {"slot", Value(result.slot)},
        {"memory_size", Value(static_cast<int>(result.memory_size))}, {"committed", Value(result.committed)}
    });
}

TurnResult result_from_value(const Value& value) {
    object_at(value, "saved_turn.result");
    TurnResult result;
    result.status = string_at(value, "status", "saved_turn.result");
    result.text = string_at(value, "text", "saved_turn.result");
    result.turn_id = string_at(value, "turn_id", "saved_turn.result");
    result.npc_id = string_at(value, "npc_id", "saved_turn.result");
    result.intent = string_at(value, "intent", "saved_turn.result");
    result.decision = string_at(value, "decision", "saved_turn.result");
    result.fact_key = string_at(value, "fact_key", "saved_turn.result");
    result.fact_value = string_at(value, "fact_value", "saved_turn.result");
    result.knowledge_source = string_at(value, "knowledge_source", "saved_turn.result");
    result.activity = string_at(value, "activity", "saved_turn.result");
    result.location = string_at(value, "location", "saved_turn.result");
    result.day = bounded_int(value, "day", "saved_turn.result", 1, 1000000000);
    result.slot = string_at(value, "slot", "saved_turn.result");
    result.memory_size = static_cast<std::size_t>(bounded_int(value, "memory_size", "saved_turn.result", 0, 100000));
    const Value& committed = required(value, "committed", "saved_turn.result");
    if (!committed.is_bool()) throw std::runtime_error("saved_turn.result.committed must be a boolean");
    result.committed = committed.as_bool();
    return result;
}

Value state_to_json(const State& state, const Content& content) {
    Value::Array world_events;
    for (const auto& event : state.world_events) world_events.push_back(event_to_json(event));
    Value::Array npcs;
    for (const auto& npc : state.npcs) {
        Value::Array beliefs;
        for (const auto& belief : npc.beliefs) beliefs.push_back(belief_to_json(belief));
        Value::Array memory;
        for (const auto& event : npc.memory) memory.push_back(event_to_json(event));
        npcs.emplace_back(Value::Object{
            {"id", Value(npc.id)}, {"energy", Value(npc.energy)}, {"mood", Value(npc.mood)},
            {"activity", Value(npc.activity)}, {"location", Value(npc.location)},
            {"beliefs", Value(std::move(beliefs))}, {"memory", Value(std::move(memory))},
            {"last_intent", Value(npc.last_intent)}, {"last_fact", Value(npc.last_fact)}
        });
    }
    Value::Array turns;
    for (const auto& turn : state.recent_turns) {
        turns.emplace_back(Value::Object{
            {"turn_id", Value(turn.turn_id)}, {"npc_id", Value(turn.npc_id)}, {"input", Value(turn.input)},
            {"result", result_to_value(turn.result)}
        });
    }
    return Value(Value::Object{
        {"save_version", Value(1)}, {"world_version", Value(content.world_version)}, {"day", Value(state.day)},
        {"slot", Value(state.slot)}, {"next_event", Value(static_cast<double>(state.next_event))},
        {"world_events", Value(std::move(world_events))}, {"npcs", Value(std::move(npcs))},
        {"recent_turns", Value(std::move(turns))}
    });
}

State state_from_json(const Value& root, const Content& content) {
    object_at(root, "save");
    if (int_at(root, "save_version", "save") != 1) throw std::runtime_error("unsupported save version");
    if (string_at(root, "world_version", "save") != content.world_version) throw std::runtime_error("save world version does not match content");

    State state;
    state.day = bounded_int(root, "day", "save", 1, 1000000000);
    state.slot = string_at(root, "slot", "save");
    if (std::find(content.slots.begin(), content.slots.end(), state.slot) == content.slots.end()) throw std::runtime_error("save has an unknown slot");
    const Value& next_event = required(root, "next_event", "save");
    if (!next_event.is_number() || !std::isfinite(next_event.as_number()) || std::floor(next_event.as_number()) != next_event.as_number() ||
        next_event.as_number() < 1 || next_event.as_number() > 9007199254740991.0) {
        throw std::runtime_error("save.next_event is invalid");
    }
    state.next_event = static_cast<long long>(next_event.as_number());

    for (const auto& item : array_at(required(root, "world_events", "save"), "save.world_events")) {
        state.world_events.push_back(parse_event(item, "save.world_events"));
    }
    if (state.world_events.size() > static_cast<std::size_t>(content.limits.world_events)) throw std::runtime_error("save exceeds world event budget");

    const auto& saved_npcs = array_at(required(root, "npcs", "save"), "save.npcs");
    if (saved_npcs.size() != content.npcs.size()) throw std::runtime_error("save NPC count does not match content");
    for (std::size_t i = 0; i < saved_npcs.size(); ++i) {
        const auto& item = saved_npcs[i];
        object_at(item, "save.npc");
        NpcState npc;
        npc.id = string_at(item, "id", "save.npc");
        if (npc.id != content.npcs[i].id) throw std::runtime_error("save NPC order or identity does not match content");
        npc.energy = bounded_int(item, "energy", "save.npc", 0, 100);
        npc.mood = bounded_int(item, "mood", "save.npc", 0, 100);
        npc.activity = string_at(item, "activity", "save.npc");
        npc.location = string_at(item, "location", "save.npc");
        npc.last_intent = string_at(item, "last_intent", "save.npc");
        npc.last_fact = string_at(item, "last_fact", "save.npc");
        for (const auto& belief_value : array_at(required(item, "beliefs", "save.npc"), "save.npc.beliefs")) {
            Belief belief = parse_belief(belief_value, "save.npc.beliefs");
            if (!content.facts.contains(belief.fact)) throw std::runtime_error("save belief references an unknown fact");
            belief.acquired_day = bounded_int(belief_value, "acquired_day", "save.npc.beliefs", 1, 1000000000);
            npc.beliefs.push_back(std::move(belief));
        }
        for (const auto& event_value : array_at(required(item, "memory", "save.npc"), "save.npc.memory")) {
            Event event = parse_event(event_value, "save.npc.memory");
            if (event.npc_id != npc.id) throw std::runtime_error("save memory belongs to another NPC");
            npc.memory.push_back(std::move(event));
        }
        if (npc.memory.size() > static_cast<std::size_t>(content.limits.memory_events_per_npc)) throw std::runtime_error("save exceeds NPC memory budget");
        state.npcs.push_back(std::move(npc));
    }

    std::set<std::string> turn_ids;
    for (const auto& item : array_at(required(root, "recent_turns", "save"), "save.recent_turns")) {
        object_at(item, "saved_turn");
        CachedTurn turn;
        turn.turn_id = string_at(item, "turn_id", "saved_turn");
        turn.npc_id = string_at(item, "npc_id", "saved_turn");
        turn.input = string_at(item, "input", "saved_turn");
        turn.result = result_from_value(required(item, "result", "saved_turn"));
        if (turn.turn_id.empty() || turn.result.turn_id != turn.turn_id || turn.result.npc_id != turn.npc_id ||
            !turn_ids.insert(turn.turn_id).second) {
            throw std::runtime_error("save contains an invalid or duplicate turn");
        }
        npc_at(state, turn.npc_id);
        state.recent_turns.push_back(std::move(turn));
    }
    if (state.recent_turns.size() > static_cast<std::size_t>(content.limits.recent_turns)) throw std::runtime_error("save exceeds turn cache budget");
    return state;
}

int slot_index(const Content& content, const std::string& slot) {
    const auto found = std::find(content.slots.begin(), content.slots.end(), slot);
    if (found == content.slots.end()) throw std::runtime_error("unknown slot: " + slot);
    return static_cast<int>(found - content.slots.begin());
}

} // namespace

struct Engine::Impl {
    Content content;
    State state;

    explicit Impl(const std::string& path) : content(parse_content(path)), state(initial_state(content)) {}

    TurnResult finish(State next, TurnResult result, const std::string& input, bool committed) {
        result.day = next.day;
        result.slot = next.slot;
        result.committed = committed;
        result.memory_size = npc_at(next, result.npc_id).memory.size();
        next.recent_turns.push_back(CachedTurn{result.turn_id, result.npc_id, input, result});
        while (next.recent_turns.size() > static_cast<std::size_t>(content.limits.recent_turns)) next.recent_turns.pop_front();
        state = std::move(next);
        return result;
    }

    TurnResult respond(const std::string& npc_id, const std::string& input, const std::string& turn_id) {
        if (turn_id.empty()) throw std::runtime_error("turn_id cannot be empty");
        npc_at(state, npc_id);
        const auto cached = std::find_if(state.recent_turns.begin(), state.recent_turns.end(), [&](const CachedTurn& turn) {
            return turn.turn_id == turn_id;
        });
        if (cached != state.recent_turns.end()) {
            if (cached->npc_id != npc_id || cached->input != input) throw std::runtime_error("turn_id was already used with different input");
            return cached->result;
        }

        State next = state;
        const auto& definition = npc_content(content, npc_id);
        TurnResult result;
        result.turn_id = turn_id;
        result.npc_id = npc_id;
        result.day = state.day;
        result.slot = state.slot;

        const auto fail = [&](const std::string& status, const std::string& decision, const std::string& response_key) {
            result.status = status;
            result.decision = decision;
            result.text = render(content, definition, result, response_key);
            return finish(std::move(next), std::move(result), input, false);
        };

        if (codepoint_count(input) > static_cast<std::size_t>(content.limits.input_codepoints)) {
            return fail("too_long", "input_limit", "unsupported.input");
        }
        if (contains_unsupported_language(input)) return fail("unsupported", "language", "unsupported.language");

        const std::string text = normalize(input);
        if (text.empty()) return fail("clarify", "empty_input", "ambiguous.intent");
        if (contains_negation(text)) return fail("unsupported", "negation", "unsupported.negation");

        int best_score = 0;
        bool tied = false;
        for (const auto& rule : content.intent_rules) {
            int score = 0;
            for (const auto& phrase : rule.phrases) {
                if (contains(text, phrase)) score = std::max(score, static_cast<int>(codepoint_count(phrase)));
            }
            if (score == 0) continue;
            if (score > best_score) {
                best_score = score;
                result.intent = rule.intent;
                tied = false;
            } else if (score == best_score) {
                tied = true;
            }
        }
        if (best_score == 0) {
            for (const auto& topic : content.topic_rules) {
                if (std::any_of(topic.keywords.begin(), topic.keywords.end(), [&](const std::string& keyword) { return contains(text, keyword); })) {
                    result.intent = "ask_belief";
                    best_score = 1;
                    break;
                }
            }
        }
        if (best_score == 0 && looks_like_question(text)) {
            result.intent = "ask_belief";
            best_score = 1;
        }
        if (best_score == 0) return fail("unknown", "intent", "unknown.intent");
        if (tied) {
            result.intent.clear();
            return fail("ambiguous", "intent", "ambiguous.intent");
        }

        int query_day = state.day;
        std::string query_slot = state.slot;
        if (contains(text, "明天")) return fail("unsupported", "future_time", "unsupported.time");
        if (contains(text, "昨天") && contains(text, "昨晚")) return fail("ambiguous", "time", "ambiguous.intent");
        if (contains(text, "昨晚")) {
            query_day = state.day - 1;
            query_slot = "evening";
        } else {
            if (contains(text, "昨天")) query_day = state.day - 1;
            const std::vector<std::pair<std::string, std::string>> time_words = {
                {"早上", "morning"}, {"上午", "morning"}, {"下午", "afternoon"},
                {"晚上", "evening"}, {"傍晚", "evening"}, {"夜里", "night"}, {"夜晚", "night"}
            };
            std::string explicit_slot;
            for (const auto& [word, slot] : time_words) {
                if (!contains(text, word)) continue;
                if (!explicit_slot.empty() && explicit_slot != slot) return fail("ambiguous", "time", "ambiguous.intent");
                explicit_slot = slot;
            }
            if (!explicit_slot.empty()) query_slot = explicit_slot;
        }
        if (!content.slots.empty() && std::find(content.slots.begin(), content.slots.end(), query_slot) == content.slots.end()) {
            return fail("unsupported", "time_slot", "unsupported.time");
        }

        auto& npc = npc_at(next, npc_id);
        result.activity = npc.activity;
        result.location = npc.location;
        result.status = "ok";
        result.decision = "answer";
        bool committed = false;

        if (result.intent == "ask_activity" || result.intent == "ask_location") {
            const auto found = std::find_if(npc.memory.rbegin(), npc.memory.rend(), [&](const Event& event) {
                return event.day == query_day && event.slot == query_slot;
            });
            if (found == npc.memory.rend()) {
                result.status = "unknown";
                result.decision = "no_memory";
                result.text = render(content, definition, result, "unknown.memory");
                return finish(std::move(next), std::move(result), input, false);
            }
            result.fact_key = result.intent == "ask_activity" ? "activity" : "location";
            result.fact_value = result.intent == "ask_activity" ? found->activity : found->location;
            result.knowledge_source = "episodic_memory";
            result.activity = found->activity;
            result.location = found->location;
        } else if (result.intent == "ask_belief") {
            if (!answer_clauses(content, npc, input, result)) {
            std::string fact;
            int topic_score = 0;
            int topic_matches = 0;
            bool topic_exact = false;
            bool topic_tied = false;
            std::vector<std::string> tied_facts;
            for (const auto& topic : content.topic_rules) {
                int score = 0;
                int matches = 0;
                bool exact = false;
                for (const auto& keyword : topic.keywords) {
                    if (!contains(text, keyword)) continue;
                    ++matches;
                    exact = exact || text == keyword;
                    score = std::max(score, static_cast<int>(codepoint_count(keyword)));
                }
                if (score == 0) continue;
                const bool better = (exact && !topic_exact) ||
                    (exact == topic_exact && (score > topic_score || (score == topic_score && matches > topic_matches)));
                if (better) {
                    topic_score = score;
                    topic_matches = matches;
                    topic_exact = exact;
                    fact = topic.fact;
                    topic_tied = false;
                    tied_facts.assign(1, topic.fact);
                } else if (exact == topic_exact && score == topic_score && matches == topic_matches && fact != topic.fact) {
                    topic_tied = true;
                    tied_facts.push_back(topic.fact);
                }
            }
            if (topic_tied) {
                const bool protected_topic = std::any_of(tied_facts.begin(), tied_facts.end(), [](const std::string& id) {
                    return id == "world_origin" || id == "future_journey";
                });
                if (protected_topic) return fail("ambiguous", "topic", "ambiguous.intent");
                std::vector<const Belief*> combined;
                for (const auto& id : tied_facts) {
                    const auto found = std::find_if(npc.beliefs.begin(), npc.beliefs.end(), [&](const Belief& belief) { return belief.fact == id; });
                    if (found != npc.beliefs.end()) combined.push_back(&*found);
                    if (combined.size() == 2) break;
                }
                if (combined.size() == 2) {
                    const std::string value = join_values(combined[0]->value, combined[1]->value);
                    if (codepoint_count(value) <= 60) {
                        result.fact_key = combined[0]->fact + "+" + combined[1]->fact;
                        result.fact_value = value;
                        result.knowledge_source = combined[0]->source + "+" + combined[1]->source;
                    }
                }
            }
            if (result.fact_key.empty()) {
                if (fact.empty()) return fail("unknown", "topic", "unknown.belief");
                const auto found = std::find_if(npc.beliefs.begin(), npc.beliefs.end(), [&](const Belief& belief) { return belief.fact == fact; });
                if (found == npc.beliefs.end()) {
                    result.fact_key = fact;
                    result.status = "unknown";
                    result.decision = "no_belief";
                    result.text = render(content, definition, result, "unknown.belief");
                    return finish(std::move(next), std::move(result), input, false);
                }
                result.fact_key = found->fact;
                result.fact_value = found->value;
                result.knowledge_source = found->source;
            }
            }
        } else if (result.intent == "request_rest") {
            if (npc.activity == "rest") {
                result.decision = "already_rest";
            } else if (npc.energy <= 35 || definition.warmth >= 50) {
                result.decision = "accept";
                npc.activity = "rest";
                npc.energy = std::min(100, npc.energy + 10);
                result.activity = npc.activity;
                Event event;
                event.id = "runtime-" + std::to_string(next.next_event++);
                event.npc_id = npc_id;
                event.day = next.day;
                event.slot = next.slot;
                event.activity = npc.activity;
                event.location = npc.location;
                event.reason = "player_request";
                remember(next, content, event);
                committed = true;
            } else {
                result.decision = "refuse";
            }
        } else if (result.intent == "greet") {
            npc.mood = std::min(100, npc.mood + 1);
            committed = true;
        }

        npc.last_intent = result.intent;
        npc.last_fact = result.fact_key;
        result.text = render(content, definition, result, result.intent + "." + result.decision);
        return finish(std::move(next), std::move(result), input, committed);
    }

    void advance(int day, const std::string& slot) {
        slot_index(content, slot);
        if (day < state.day || (day == state.day && slot_index(content, slot) <= slot_index(content, state.slot))) {
            throw std::runtime_error("game clock can only move forward");
        }
        State next = state;
        next.day = day;
        next.slot = slot;
        for (auto& npc : next.npcs) {
            const auto& definition = npc_content(content, npc.id);
            const ScheduleEntry* recurring = nullptr;
            const ScheduleEntry* exact = nullptr;
            for (const auto& entry : definition.schedule) {
                if (entry.slot != slot) continue;
                if (entry.day == day) exact = &entry;
                else if (entry.day == 0) recurring = &entry;
            }
            const ScheduleEntry* selected = exact ? exact : recurring;
            std::string activity = selected ? selected->activity : npc.activity;
            std::string location = selected ? selected->location : npc.location;
            std::string reason = selected ? "schedule" : "continue";
            int best_score = selected ? selected->priority : 0;
            if (activity == npc.activity) best_score += 10;
            const int rest_score = npc.energy < 35 ? (35 - npc.energy) * 2 : std::numeric_limits<int>::min();
            if (rest_score > best_score) {
                activity = "rest";
                location = npc.location;
                reason = "need_rest";
            }
            npc.activity = activity;
            npc.location = location;
            if (activity == "sleep") npc.energy = std::min(100, npc.energy + 25);
            else if (activity == "rest") npc.energy = std::min(100, npc.energy + 15);
            else if (activity == "work") npc.energy = std::max(0, npc.energy - 8);
            else npc.energy = std::max(0, npc.energy - 3);

            Event event;
            event.id = "runtime-" + std::to_string(next.next_event++);
            event.npc_id = npc.id;
            event.day = day;
            event.slot = slot;
            event.activity = activity;
            event.location = location;
            event.reason = reason;
            remember(next, content, event);
        }
        state = std::move(next);
    }
};

Engine::Engine(const std::string& content_path) : impl_(std::make_unique<Impl>(content_path)) {}
Engine::~Engine() = default;
Engine::Engine(Engine&&) noexcept = default;
Engine& Engine::operator=(Engine&&) noexcept = default;

TurnResult Engine::respond(const std::string& npc_id, const std::string& input, const std::string& turn_id) {
    return impl_->respond(npc_id, input, turn_id);
}

void Engine::advance(int day, const std::string& slot) { impl_->advance(day, slot); }
std::string Engine::save_state() const { return state_to_json(impl_->state, impl_->content).dump(); }
void Engine::load_state(std::string_view save_data) { impl_->state = state_from_json(Value::parse(save_data), impl_->content); }
std::string to_json(const TurnResult& result) { return result_to_value(result).dump(); }

} // namespace npc
