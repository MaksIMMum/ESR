/**
 * games_workers.hpp - desktop multi-core rendering for the games (std::thread).
 *
 * The desktop counterpart of the two FreeRTOS tasks in main/games_main.cpp:
 * the calling thread runs the game logic and worker 0, helper threads run
 * workers 1 .. n-1. Each frame:
 *
 *   games_frame_begin()  ->  wake the helpers  ->  games_frame_render(0)
 *   ->  wait for the helpers  ->  games_frame_end()
 *
 *   games_set_workers(2, 8, &cfg, format);   // ESR contexts + stripes
 *   GameWorkers workers;
 *   workers.start(2);
 *   workers.frame(&in, dt);                  // instead of games_frame()
 */
#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include "game.h"

class GameWorkers {
public:
    GameWorkers() = default;
    GameWorkers(const GameWorkers&) = delete;
    GameWorkers& operator=(const GameWorkers&) = delete;
    ~GameWorkers() { stop(); }

    /** Start helper threads for workers 1 .. workers-1 (after games_set_workers). */
    void start(int workers) {
        stop();
        std::lock_guard<std::mutex> lk(m_);
        quit_ = false;
        n_ = workers < 1 ? 1 : workers;
        for (int k = 1; k < n_; ++k) {
            threads_.emplace_back([this, k, seen = gen_] { loop(k, seen); });
        }
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lk(m_);
            quit_ = true;
            ++gen_;
        }
        wake_.notify_all();
        for (std::thread& t : threads_) t.join();
        threads_.clear();
        n_ = 1;
    }

    /** One frame: logic + record here, then every worker draws its rows. */
    void frame(const game_input_t* in, float dt) {
        games_frame_begin(in, dt);
        if (n_ > 1) {
            {
                std::lock_guard<std::mutex> lk(m_);
                pending_ = n_ - 1;
                ++gen_;
            }
            wake_.notify_all();
        }
        games_frame_render(0);
        if (n_ > 1) {
            std::unique_lock<std::mutex> lk(m_);
            done_.wait(lk, [this] { return pending_ == 0; });
        }
        games_frame_end();
    }

private:
    void loop(int worker, uint64_t seen) {
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(m_);
                wake_.wait(lk, [&] { return gen_ != seen; });
                seen = gen_;
                if (quit_) return;
            }
            games_frame_render(worker);
            {
                std::lock_guard<std::mutex> lk(m_);
                if (--pending_ == 0) done_.notify_one();
            }
        }
    }

    std::mutex m_;
    std::condition_variable wake_, done_;
    std::vector<std::thread> threads_;
    uint64_t gen_ = 0;
    int pending_ = 0;
    int n_ = 1;
    bool quit_ = false;
};
