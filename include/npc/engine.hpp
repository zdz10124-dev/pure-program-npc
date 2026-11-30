#pragma once

#include <memory>
#include <string>
#include <string_view>

namespace npc {

struct TurnResult {
    std::string status;
    std::string text;
    std::string turn_id;
    std::string npc_id;
    std::string intent;
    std::string decision;
    std::string fact_key;
    std::string fact_value;
    std::string knowledge_source;
    std::string activity;
    std::string location;
    int day = 0;
    std::string slot;
    std::size_t memory_size = 0;
    bool committed = false;
};

class Engine {
public:
    explicit Engine(const std::string& content_path);
    ~Engine();

    Engine(Engine&&) noexcept;
    Engine& operator=(Engine&&) noexcept;
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    TurnResult respond(const std::string& npc_id, const std::string& input, const std::string& turn_id);
    void advance(int day, const std::string& slot);

    std::string save_state() const;
    void load_state(std::string_view save_data);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::string to_json(const TurnResult& result);

} // namespace npc
