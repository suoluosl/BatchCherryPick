#pragma once

#include <windows.h>

#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "git_execute.h"

namespace execution {

inline constexpr UINT Ready = WM_APP + 13;

struct Update {
    std::vector<std::wstring> log;
    std::optional<workflow::Conflict> decision;
    std::optional<workflow::AlreadyApplied> alreadyApplied;
    std::optional<std::vector<workflow::Outcome>> result;
};

class Worker {
    struct State {
        std::mutex mutex;
        std::condition_variable decisionReady;
        HWND listener = nullptr;
        bool running = false;
        Update pending;
        std::optional<workflow::FailureChoice> answer;
        std::optional<workflow::AlreadyAppliedChoice> alreadyAppliedAnswer;
    };

public:
    bool start(HWND window, workflow::Plan plan) {
        const auto state = state_;
        {
            std::lock_guard lock(state->mutex);
            if (state->running) {
                return false;
            }
            state->running = true;
            state->listener = window;
            state->answer.reset();
            state->alreadyAppliedAnswer.reset();
            state->pending = {};
        }
        try {
            std::thread([state, plan = std::move(plan)] {
                const auto notify = [&state] {
                    return state->listener && PostMessageW(state->listener, Ready, 0, 0);
                };
                const auto log = [&state, &notify](const std::wstring& line) {
                    std::lock_guard lock(state->mutex);
                    state->pending.log.push_back(line);
                    notify();
                };
                const auto resolve = [&state, &notify](const workflow::Conflict& conflict) {
                    std::unique_lock lock(state->mutex);
                    state->pending.decision = conflict;
                    notify();
                    state->decisionReady.wait(lock, [&] { return state->answer || !state->listener; });
                    const auto choice = state->answer.value_or(workflow::FailureChoice::KeepApplied);
                    state->answer.reset();
                    return choice;
                };
                const auto chooseAlreadyApplied = [&state, &notify](const workflow::AlreadyApplied& commit) {
                    std::unique_lock lock(state->mutex);
                    state->pending.alreadyApplied = commit;
                    if (!notify()) {
                        state->pending.alreadyApplied.reset();
                        return workflow::AlreadyAppliedChoice::AbortBatch;
                    }
                    state->decisionReady.wait(lock, [&] { return state->alreadyAppliedAnswer || !state->listener; });
                    const auto choice = state->alreadyAppliedAnswer.value_or(
                        workflow::AlreadyAppliedChoice::AbortBatch);
                    state->alreadyAppliedAnswer.reset();
                    return choice;
                };
                std::vector<workflow::Outcome> result;
                try {
                    result = workflow::execute(plan, log, resolve, chooseAlreadyApplied);
                } catch (...) {
                    log(L"执行异常中断，请检查目标分支和工作区。");
                }
                std::lock_guard lock(state->mutex);
                state->pending.result = std::move(result);
                state->running = false;
                notify();
            }).detach();
        } catch (...) {
            std::lock_guard lock(state->mutex);
            state->running = false;
            return false;
        }
        return true;
    }

    void choose(workflow::FailureChoice answer) {
        std::lock_guard lock(state_->mutex);
        state_->answer = answer;
        state_->decisionReady.notify_one();
    }

    void choose(workflow::AlreadyAppliedChoice answer) {
        std::lock_guard lock(state_->mutex);
        state_->alreadyAppliedAnswer = answer;
        state_->decisionReady.notify_one();
    }

    Update take() {
        std::lock_guard lock(state_->mutex);
        return std::exchange(state_->pending, {});
    }

    void close() {
        std::lock_guard lock(state_->mutex);
        state_->listener = nullptr;
        state_->decisionReady.notify_one();
    }

private:
    std::shared_ptr<State> state_ = std::make_shared<State>();
};

} // namespace execution
