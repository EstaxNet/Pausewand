// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "library.hpp"

#include "unreal/calls.hpp"
#include "../common/module.hpp"

#include <pausewand.h>

#include <algorithm>
#include <format>
#include <set>
#include <string>

namespace library {
namespace {

using xm::modules::g_host;
using xm::modules::say;

// Said once for each function: it is asked again at every look.
void tellOnce(const xm::ManifestCall& call, const std::string& why)
{
    static std::set<std::string> told;
    const std::string name = call.objectClass + "." + call.function;
    if (told.insert(name).second)
        say(name + ": " + why);
}

// One call about an object, made ready on the holder's thread.
struct Ask {
    std::uintptr_t library = 0, function = 0; // 0: the game has not got it
    std::vector<std::uint8_t> params;
    std::uintptr_t about = 0;
    std::int32_t index = -1; // that object's, to know it freed
    bool done = false;
};

struct Pass {
    const xm::unreal::Reader& ue; // the holder's: its thread waits for the pass
    std::vector<Ask> asks;
};

// On the game thread: an object freed or destroyed since the ask was made is not handed to the game.
void callAll(void* context)
{
    auto& pass = *static_cast<Pass*>(context);
    for (Ask& ask : pass.asks)
        ask.done = ask.function && objects::alive(pass.ue, *g_host, ask.about, ask.index) && calls::callHere(ask.library, ask.function, ask.params.data());
}

Ask askOf(const xm::unreal::Reader& ue, const objects::Calls& calls, std::uintptr_t pawn, const xm::ManifestCall& call, std::uintptr_t about)
{
    Ask ask{.library = calls.object(ue, call.objectClass, pawn), .about = about, .index = objects::indexOf(*g_host, about)};
    const std::uintptr_t function = ask.library ? calls::findFunction(ue, ue.classOf(ask.library), call.function) : 0;
    std::vector<std::string> args;
    for (const std::string& word : call.args)
        args.push_back(word == "{this}" ? std::format("{:X}", about) : calls.argument(ue, word, pawn));
    const std::string failed = function ? calls::fillParams(ue, objects::gameRead(g_host), function, args, ask.params) : "not found";
    if (failed.empty())
        ask.function = function;
    else
        tellOnce(call, failed);
    return ask;
}

// "" when the game's thread took the pass.
std::string make(Pass& pass)
{
    const auto ready = std::ranges::find_if(pass.asks, [](const Ask& ask) { return ask.function != 0; });
    return ready == pass.asks.end() ? std::string{} : calls::callNative(ready->library, callAll, &pass);
}

} // namespace

std::vector<std::optional<float>> numbers(const xm::unreal::Reader& ue, const objects::Calls& calls, std::uintptr_t pawn,
                                          const std::vector<Question>& questions)
{
    Pass pass{ue, {}};
    for (const Question& question : questions)
        pass.asks.push_back(askOf(ue, calls, pawn, *question.call, question.object));
    if (!make(pass).empty())
        return {};
    std::vector<std::optional<float>> answers(questions.size());
    for (std::size_t i = 0; i < answers.size(); ++i) {
        const Ask& ask = pass.asks[i];
        const auto field = ask.done ? ue.returnField(ask.function) : std::nullopt;
        if (field && field->offset >= 0 && static_cast<std::size_t>(field->offset + field->size) <= ask.params.size())
            answers[i] = objects::numberIn(*g_host, reinterpret_cast<std::uintptr_t>(ask.params.data() + field->offset), *field);
    }
    return answers;
}

bool run(const xm::unreal::Reader& ue, const objects::Calls& calls, std::uintptr_t pawn, const std::vector<xm::ManifestCall>& steps,
         std::uintptr_t object)
{
    Pass pass{ue, {}};
    for (const xm::ManifestCall& step : steps)
        pass.asks.push_back(askOf(ue, calls, pawn, step, object));
    return make(pass).empty() && std::ranges::all_of(pass.asks, &Ask::done);
}

} // namespace library
