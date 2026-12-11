#pragma once

#include <windows.h>

#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "git.h"

namespace reads {

inline constexpr UINT Ready = WM_APP + 11;

enum class Kind { Repository, LocalBranches, RemoteBranches, Commits };

struct Request {
    Kind kind;
    std::wstring path;
    std::wstring revision;
    std::size_t offset = 0;
    std::size_t generation = 0;
};

struct Reply {
    Request request;
    git::Repository repository{};
    std::vector<git::Branch> branches;
    std::vector<git::Commit> commits;
    std::wstring error;
};

class Queue {
    struct Lane {
        bool running = false;
        std::deque<Request> pending;
    };

    struct State {
        std::mutex mutex;
        HWND listener = nullptr;
        Lane local;
        Lane remote;
        std::vector<Reply> replies;
    };

public:
    void open(HWND window) {
        std::lock_guard lock(state_->mutex);
        state_->listener = window;
    }

    void close() {
        std::lock_guard lock(state_->mutex);
        state_->listener = nullptr;
        state_->local.pending.clear();
        state_->remote.pending.clear();
        state_->replies.clear();
    }

    bool submit(Request request) {
        std::lock_guard lock(state_->mutex);
        if (!state_->listener) {
            return false;
        }
        const bool remote = request.kind == Kind::RemoteBranches;
        auto& lane = remote ? state_->remote : state_->local;
        if (request.kind == Kind::Commits) {
            std::erase_if(lane.pending, [](const Request& old) { return old.kind == Kind::Commits; });
        }
        lane.pending.push_back(std::move(request));
        if (lane.running) {
            return true;
        }
        lane.running = true;
        try {
            std::thread(run, state_, remote).detach();
        } catch (...) {
            lane.running = false;
            lane.pending.pop_back();
            return false;
        }
        return true;
    }

    std::vector<Reply> take() {
        std::lock_guard lock(state_->mutex);
        return std::exchange(state_->replies, {});
    }

private:
    static void run(const std::shared_ptr<State>& state, bool remote) {
        auto& lane = remote ? state->remote : state->local;
        for (;;) {
            Request request{};
            {
                std::lock_guard lock(state->mutex);
                if (!state->listener || lane.pending.empty()) {
                    lane.running = false;
                    return;
                }
                request = std::move(lane.pending.front());
                lane.pending.pop_front();
            }
            Reply reply{std::move(request), {}, {}, {}, {}};
            try {
                switch (reply.request.kind) {
                case Kind::Repository: {
                    auto result = git::inspectRepository(reply.request.path);
                    reply.repository = std::move(result.value);
                    reply.error = std::move(result.error);
                    break;
                }
                case Kind::LocalBranches:
                case Kind::RemoteBranches: {
                    auto result = git::loadBranches(reply.request.path, remote);
                    reply.branches = std::move(result.value);
                    reply.error = std::move(result.error);
                    break;
                }
                case Kind::Commits: {
                    auto result = git::loadCommits(reply.request.path, reply.request.revision,
                                                   reply.request.offset, 51);
                    reply.commits = std::move(result.value);
                    reply.error = std::move(result.error);
                    break;
                }
                }
            } catch (...) {
                reply.error = L"后台 Git 查询失败。";
            }
            std::lock_guard lock(state->mutex);
            if (state->listener) {
                state->replies.push_back(std::move(reply));
                PostMessageW(state->listener, Ready, 0, 0);
            }
        }
    }

    std::shared_ptr<State> state_ = std::make_shared<State>();
};

} // namespace reads
