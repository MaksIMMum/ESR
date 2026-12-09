/**
 * test_games.cpp - gameplay tests for ESR Arcade (games/).
 *
 * Drives the games through the public game.h interface with scripted input
 * and checks the outcomes via games_status():
 *   - menu navigation, starting games, the hold-both-buttons exit gesture
 *   - each 2-player game: the CPU beats an idle player, rematch resets the
 *     score, nothing scores on its own when nobody plays
 *   - drone: flying straight through the first gate counts it, respawn
 *   - reactor: walls and the locked door block, the key opens the door,
 *     shooting kills a robot, robots kill an idle player, the exit wins
 *   - a long random-input "fuzz" run of every game checking invariants
 *     (no ESR errors, scores in range, something rendered every frame)
 *   - multi-core rendering: 2 workers (stripes, halves; sequential and on two
 *     threads) produce exactly the same frames as 1 worker
 * Finally prints the per-frame rendering workload of every game.
 *
 *   ./test_games [fuzz_seconds_per_game]
 */
#include <math.h>
#include <stdio.h>

#include <chrono>
#include <stdlib.h>
#include <string.h>

#include "esr/esr.h"
#include "game.h"
#include "games_workers.hpp"

static uint8_t  s_color[GAME_H][GAME_W][3];
static uint16_t s_depth[GAME_H][GAME_W];

static int s_checks = 0, s_failures = 0;

#define CHECK(cond, ...)                                              \
    do {                                                              \
        ++s_checks;                                                   \
        if (!(cond)) {                                                \
            ++s_failures;                                             \
            printf("  FAIL %s:%d: %s -- ", __FILE__, __LINE__, #cond); \
            printf(__VA_ARGS__);                                      \
            printf("\n");                                             \
        }                                                             \
    } while (0)

static const float DT = 1.0f / 30.0f;
static const game_input_t IDLE = {};

static game_status_t status() {
    game_status_t s;
    games_status(&s);
    return s;
}

/** Run frames with a fixed input; stop early when pred(status) is true. */
template <typename Pred>
static float run_until(const game_input_t& in, float max_seconds, Pred pred) {
    float t = 0.0f;
    while (t < max_seconds) {
        games_frame(&in, DT);
        t += DT;
        if (esr_get_error() != ESR_OK) return -1.0f;
        if (pred(status())) return t;
    }
    return t;
}

static void run(const game_input_t& in, float seconds) {
    run_until(in, seconds, [](const game_status_t&) { return false; });
}

static void tap(int player) {
    game_input_t in = {};
    in.p[player].down = true;
    games_frame(&in, DT);
    games_frame(&IDLE, DT);
}

/* ------------------------------------------------------------------ */

static void test_menu() {
    printf("menu\n");
    CHECK(games_current() == GAME_MENU, "starts in the menu");
    run(IDLE, 0.5f);
    tap(0); // first entry = Bumper Sumo
    CHECK(games_current() == GAME_SUMO, "button starts the selected game (got %d)", games_current());

    game_input_t both = {};
    both.p[0].down = both.p[1].down = true;
    run(both, 0.6f);
    CHECK(games_current() == GAME_SUMO, "short press of both buttons must not exit");
    run(IDLE, 0.1f);
    run(both, 1.5f);
    CHECK(games_current() == GAME_MENU, "holding both buttons returns to the menu");
    run(IDLE, 0.5f);

    // Down three times -> Drone Gates (4th entry), using the right stick.
    for (int k = 0; k < 3; ++k) {
        game_input_t down = {};
        down.p[1].y = -1.0f;
        run(down, 0.1f);
        run(IDLE, 0.1f);
    }
    tap(1);
    CHECK(games_current() == GAME_DRONE, "stick down x3 + button opens Drone Gates (got %d)",
          games_current());
}

static void test_vs_cpu(game_id_t id, int win_score, float max_seconds) {
    printf("%s vs CPU\n", games_name(id));
    games_start(id, true);
    const float t = run_until(IDLE, max_seconds, [](const game_status_t& s) { return s.match_over; });
    const game_status_t s = status();
    CHECK(t > 0.0f && s.match_over, "CPU finishes a match against an idle player within %.0f s",
          (double)max_seconds);
    CHECK(s.winner == 1, "the CPU wins (winner=%d, score %d-%d)", s.winner, s.score[0], s.score[1]);
    CHECK(s.score[1] == win_score, "CPU score is %d (got %d)", win_score, s.score[1]);
    printf("  CPU won %d-%d after %.1f s\n", s.score[1], s.score[0], (double)t);

    tap(0); // rematch
    const game_status_t r = status();
    CHECK(!r.match_over && r.score[0] == 0 && r.score[1] == 0, "button starts a rematch at 0-0");
}

static void test_idle_no_score(game_id_t id) {
    printf("%s 2P, nobody touches anything\n", games_name(id));
    games_start(id, false);
    run(IDLE, 30.0f);
    const game_status_t s = status();
    CHECK(s.score[0] == 0 && s.score[1] == 0 && !s.match_over, "no points scored (%d-%d)",
          s.score[0], s.score[1]);
}

static void test_sumo_ring_out() {
    printf("BUMPER SUMO: driving off the ring loses the round\n");
    games_start(GAME_SUMO, false);
    game_input_t in = {};
    in.p[0].x = -1.0f; // P1 drives left, away from P2, straight into the water
    const float t = run_until(in, 12.0f, [](const game_status_t& s) { return s.score[1] > 0; });
    CHECK(status().score[1] == 1 && status().score[0] == 0, "P2 gets the round (t=%.1f)", (double)t);
}

static void test_hockey_own_goal() {
    printf("HOVER HOCKEY: puck pushed into P2's goal scores for P1\n");
    games_start(GAME_HOCKEY, false);
    run(IDLE, 3.2f); // countdown; the opening puck drifts slowly
    // P1 sweeps across its half towards the centre, P2 parks its mallet at the top.
    game_input_t in = {};
    float best = 0.0f;
    for (int i = 0; i < 30 * 40 && status().score[0] == 0; ++i) {
        const float t = (float)i * DT;
        in.p[0].x = (fmodf(t, 2.0f) < 1.0f) ? 1.0f : -0.6f;
        in.p[0].y = 0.8f * sinf(t * 2.3f);
        in.p[1].y = 1.0f;
        games_frame(&in, DT);
        best = (float)status().score[0];
    }
    CHECK(best >= 1.0f, "P1 scores within 40 s of sweeping (score %d-%d)", status().score[0],
          status().score[1]);
}

static void test_drone() {
    printf("DRONE GATES\n");
    games_start(GAME_DRONE, false);
    run(IDLE, 3.2f); // countdown
    CHECK(status().score[0] == 0, "no gate before flying");
    game_input_t fwd = {};
    fwd.p[1].y = 1.0f; // right stick forward
    const float t = run_until(fwd, 6.0f, [](const game_status_t& s) { return s.score[0] >= 1; });
    CHECK(status().score[0] == 1, "flying straight from the start passes gate 1 (t=%.1f)", (double)t);

    // Keep flying straight: we leave the course, nothing else may count.
    run(fwd, 4.0f);
    CHECK(status().score[0] == 1, "missing gate 2 does not count it (got %d)", status().score[0]);

    tap(0); // respawn in front of gate 2
    run(IDLE, 0.5f);
    const float t2 = run_until(fwd, 8.0f, [](const game_status_t& s) { return s.score[0] >= 2; });
    CHECK(status().score[0] == 2, "after respawn, flying straight passes gate 2 (t=%.1f)", (double)t2);
}

/* ------------------------------------------------------------------ */

struct Workload {
    double tris_sum, px_sum, calls_sum;
    uint32_t tris_max, px_max, calls_max;
    int frames;
};

static uint32_t s_rng = 12345;
static float frand() {
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return (float)(s_rng & 0xFFFF) / 65535.0f;
}

/** Random but "human-like" input: sticks hold a direction for a while. */
static void random_input(game_input_t& in, float* hold) {
    for (int k = 0; k < 2; ++k) {
        hold[k] -= DT;
        if (hold[k] <= 0.0f) {
            hold[k] = 0.1f + frand() * 0.8f;
            const float a = frand() * 6.2831853f, m = frand() < 0.2f ? 0.0f : 0.3f + 0.7f * frand();
            in.p[k].x = cosf(a) * m;
            in.p[k].y = sinf(a) * m;
        }
        in.p[k].down = frand() < 0.08f;
    }
}

static Workload fuzz_game(game_id_t id, bool vs_cpu, float seconds) {
    games_start(id, vs_cpu);
    Workload w = {};
    game_input_t in = {};
    float hold[2] = {0, 0};
    const int frames = (int)(seconds / DT);
    const int win = (id == GAME_SUMO) ? 3 : 5;
    int bad = 0;
    for (int f = 0; f < frames && bad < 5; ++f) {
        random_input(in, hold);
        if (in.p[0].down && in.p[1].down) in.p[1].down = false; // don't trigger the exit gesture
        // Random frame times too, including hiccups (clamped by games_frame).
        games_frame(&in, DT * (0.5f + frand() * (frand() < 0.02f ? 6.0f : 1.0f)));
        const esr_result_t err = esr_get_error();
        const game_status_t s = status();
        if (err != ESR_OK) { printf("  frame %d: %s\n", f, esr_result_string(err)); ++bad; }
        if (s.id != id) { printf("  frame %d: left the game\n", f); ++bad; break; }
        if (id == GAME_REACTOR) {
            if (s.score[0] < 0 || s.score[0] > 7 || s.score[1] < 0 || s.score[1] > 100) {
                printf("  frame %d: kills %d / hp %d out of range\n", f, s.score[0], s.score[1]);
                ++bad;
            }
            if (s.match_over != (s.winner >= 0) || (s.winner == 1 && s.score[1] != 0)) {
                printf("  frame %d: end state %d / winner %d / hp %d\n", f, s.match_over, s.winner, s.score[1]);
                ++bad;
            }
        } else if (id != GAME_DRONE) {
            if (s.score[0] < 0 || s.score[1] < 0 || s.score[0] > win || s.score[1] > win) {
                printf("  frame %d: score out of range %d-%d\n", f, s.score[0], s.score[1]);
                ++bad;
            }
            if (s.match_over && s.score[s.winner] != win) {
                printf("  frame %d: winner %d has %d points\n", f, s.winner, s.score[s.winner]);
                ++bad;
            }
        } else if (s.score[0] < 0 || s.score[0] > 8) {
            printf("  frame %d: gate count %d\n", f, s.score[0]);
            ++bad;
        }
        if (s.triangles == 0 || s.pixels == 0) { printf("  frame %d: nothing drawn\n", f); ++bad; }
        w.tris_sum += s.triangles;
        w.px_sum += s.pixels;
        w.calls_sum += s.draw_calls;
        if (s.triangles > w.tris_max) w.tris_max = s.triangles;
        if (s.pixels > w.px_max) w.px_max = s.pixels;
        if (s.draw_calls > w.calls_max) w.calls_max = s.draw_calls;
        ++w.frames;
    }
    CHECK(bad == 0, "%s %s: %d invariant violations during the random run", games_name(id),
          vs_cpu ? "vs CPU" : "2P", bad);
    return w;
}

/* Reactor Run test hooks (games/reactor.cpp). */
extern "C" void reactor_debug_get(float* x, float* z, float* yaw, int* ammo, bool* has_key, float* door);
extern "C" void reactor_debug_teleport(float x, float z, float yaw);

struct ReactorView {
    float x, z, yaw, door;
    int   ammo;
    bool  key;
};
static ReactorView reactor_view() {
    ReactorView v;
    reactor_debug_get(&v.x, &v.z, &v.yaw, &v.ammo, &v.key, &v.door);
    return v;
}

/** Cell (column, row) center of the 2 m grid. */
static float cell(int c) { return (c + 0.5f) * 2.0f; }

static void test_reactor() {
    const float HALF_PI = 1.5707963f, PI_F = 3.1415927f;
    games_start(GAME_REACTOR, false);
    game_status_t s = status();
    CHECK(s.id == GAME_REACTOR && s.score[1] == 100 && s.score[0] == 0 && !s.match_over,
          "reactor starts with 100 HP, no kills");

    // Walking forward moves; walking into a wall for a long time stays outside it.
    const ReactorView v0 = reactor_view();
    game_input_t fwd = {};
    fwd.p[0].y = 1.0f;
    run(fwd, 0.5f);
    const ReactorView v1 = reactor_view();
    CHECK(v1.z > v0.z + 0.5f, "left stick up walks forward (z %.2f -> %.2f)", v0.z, v1.z);
    reactor_debug_teleport(cell(1), cell(1), PI_F); // start cell, facing the wall at row 0
    run(fwd, 3.0f);
    const ReactorView v2 = reactor_view();
    CHECK(v2.z >= 2.0f + 0.3f, "wall stops the player (z %.2f)", v2.z);

    // The yellow door (column 9, row 10) blocks without the key.
    reactor_debug_teleport(cell(9), cell(9), 0.0f); // facing +z, towards the door
    run(fwd, 3.0f);
    ReactorView v = reactor_view();
    CHECK(!v.key && v.z < 20.0f && v.door == 0.0f, "locked door blocks (z %.2f, door %.2f)", v.z, v.door);

    // Pick up the key (column 9, row 4), then the door opens and lets us through.
    reactor_debug_teleport(cell(9), cell(4), 0.0f);
    run(IDLE, 0.1f);
    CHECK(reactor_view().key, "standing on the keycard picks it up");
    reactor_debug_teleport(cell(9), cell(9), 0.0f);
    run(fwd, 4.0f);
    v = reactor_view();
    CHECK(v.door > 0.99f && v.z > 22.0f, "key opens the door and the player walks through (z %.2f)", v.z);

    // Shooting: robot at column 11, row 9 seen from column 9, facing +x.
    games_start(GAME_REACTOR, false);
    reactor_debug_teleport(cell(9), cell(9), HALF_PI);
    game_input_t fire = {};
    fire.p[1].down = true;
    const int ammo0 = reactor_view().ammo;
    float t = run_until(fire, 3.0f, [](const game_status_t& st) { return st.score[0] >= 1; });
    CHECK(t > 0.0f && status().score[0] == 1, "holding fire destroys the robot in front (%.1f s)", t);
    CHECK(reactor_view().ammo < ammo0, "firing uses ammo");

    // Robots shoot back: an idle player next to two robots eventually dies...
    games_start(GAME_REACTOR, false);
    reactor_debug_teleport(cell(10), cell(9), -HALF_PI); // next to the robot at (11, 9)
    t = run_until(IDLE, 120.0f, [](const game_status_t& st) { return st.match_over; });
    s = status();
    CHECK(s.match_over && s.winner == 1 && s.score[1] == 0, "idle player dies (%.0f s, hp %d)", t, s.score[1]);
    // ...and a button press after the end restarts the level.
    run(IDLE, 1.2f);
    tap(0);
    s = status();
    CHECK(!s.match_over && s.score[1] == 100 && s.score[0] == 0, "button restarts the level");

    // Reaching the exit pad (column 10, row 13) wins.
    reactor_debug_teleport(cell(10), cell(13) - 1.5f, 0.0f);
    t = run_until(fwd, 3.0f, [](const game_status_t& st) { return st.match_over; });
    s = status();
    CHECK(s.match_over && s.winner == 0, "walking onto the exit pad wins (%.1f s)", t);
}

/** FNV-1a of the color buffer. */
static uint64_t frame_hash() {
    const uint8_t* p = &s_color[0][0][0];
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < sizeof(s_color); ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

/**
 * Multi-core rendering: the same game with the same input, rendered with
 * 1 worker and with 2 workers in several layouts, must give identical frames.
 */
static void test_multicore(const esr_config_t& cfg) {
    struct Mode {
        const char* name;
        int workers, stripe;
        bool threads;
    };
    const Mode modes[] = {
        {"1 core", 1, 0, false},
        {"2 workers, stripes 8, 1 thread", 2, 8, false},
        {"2 cores, stripes 8", 2, 8, true},
        {"2 cores, halves (80)", 2, GAME_H / 2, true},
        {"2 cores, stripes 1", 2, 1, true},
        {"2 cores, stripes 7 (uneven)", 2, 7, true},
        {"2 cores, auto split", 2, GAMES_SPLIT_AUTO, true},
        {"2 workers, auto split, 1 thread", 2, GAMES_SPLIT_AUTO, false},
    };
    const int NMODES = (int)(sizeof(modes) / sizeof(modes[0]));
    const game_id_t games[] = {GAME_MENU, GAME_SUMO, GAME_TANKS, GAME_HOCKEY, GAME_DRONE, GAME_REACTOR};
    const int FRAMES = 240;
    static uint64_t ref[FRAMES];
    double ms[NMODES] = {};

    for (game_id_t id : games) {
        for (int m = 0; m < NMODES; ++m) {
            const Mode& md = modes[m];
            CHECK(games_set_workers(md.workers, md.stripe, &cfg, ESR_FORMAT_RGB888), "set workers");
            GameWorkers threads;
            if (md.threads) threads.start(md.workers);
            games_start(id, true);
            s_rng = 777u + (uint32_t)id;
            game_input_t in = {};
            float hold[2] = {0, 0};
            int mismatch = -1, errors = 0;
            uint64_t px_total = 0;
            static uint64_t ref_px[GAME_COUNT];
            const auto t0 = std::chrono::steady_clock::now();
            for (int f = 0; f < FRAMES; ++f) {
                random_input(in, hold);
                if (id == GAME_MENU) in = game_input_t{}; // menu keeps its selection: leave it alone
                if (in.p[0].down && in.p[1].down) in.p[1].down = false;
                if (md.threads) threads.frame(&in, DT);
                else games_frame(&in, DT);
                const game_status_t s = status();
                if (esr_get_error() != ESR_OK || s.esr_error != 0) ++errors;
                px_total += s.pixels;
                const uint64_t h = frame_hash();
                if (m == 0) ref[f] = h;
                else if (h != ref[f] && mismatch < 0) mismatch = f;
            }
            ms[m] += std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - t0).count();
            if (m == 0) ref_px[id] = px_total;
            CHECK(mismatch < 0, "%s / %s: frame %d differs from 1 core", games_name(id), md.name,
                  mismatch);
            CHECK(errors == 0, "%s / %s: %d frames with ESR errors", games_name(id), md.name, errors);
            CHECK(px_total == ref_px[id], "%s / %s: pixel count %llu != %llu", games_name(id),
                  md.name, (unsigned long long)px_total, (unsigned long long)ref_px[id]);
        }
    }
    CHECK(games_set_workers(1, 0, &cfg, ESR_FORMAT_RGB888), "back to 1 worker");
    CHECK(!games_set_workers(3, 8, &cfg, ESR_FORMAT_RGB888), "3 workers rejected");
    CHECK(!games_set_workers(2, -1, &cfg, ESR_FORMAT_RGB888), "negative stripe rejected");

    printf("multi-core rendering (all games, %d frames each; desktop timing, includes game logic):\n",
           FRAMES);
    for (int m = 0; m < NMODES; ++m)
        printf("  %-32s %8.2f ms/frame  x%.2f\n", modes[m].name, ms[m] / (6.0 * FRAMES), ms[0] / ms[m]);
}

int main(int argc, char** argv) {
    const float fuzz_seconds = (argc > 1) ? (float)atof(argv[1]) : 60.0f;
    const esr_config_t cfg = {&s_color[0][0][0], &s_depth[0][0], GAME_W, GAME_H};
    if (esr_init(&cfg) != ESR_OK || !games_init(&s_color[0][0][0], ESR_FORMAT_RGB888)) {
        printf("init failed\n");
        return 1;
    }

    test_menu();
    test_vs_cpu(GAME_SUMO, 3, 120.0f);
    test_vs_cpu(GAME_TANKS, 5, 180.0f);
    test_idle_no_score(GAME_SUMO);
    test_idle_no_score(GAME_TANKS);
    test_idle_no_score(GAME_HOCKEY);
    test_sumo_ring_out();
    test_hockey_own_goal();
    test_drone();
    test_reactor();
    test_multicore(cfg);

    printf("random-input runs: %.0f s of game time per game/mode\n", (double)fuzz_seconds);
    const struct { game_id_t id; bool cpu; } runs[] = {
        {GAME_MENU, false},  {GAME_SUMO, true},    {GAME_SUMO, false}, {GAME_TANKS, true},
        {GAME_TANKS, false}, {GAME_HOCKEY, true}, {GAME_HOCKEY, false}, {GAME_DRONE, false},
        {GAME_REACTOR, false},
    };
    printf("\n%-13s %-6s | %16s | %18s | %10s\n", "game", "mode", "triangles avg/max",
           "pixels avg/max", "draws max");
    for (const auto& r : runs) {
        if (r.id == GAME_MENU) { // the menu reacts to buttons by leaving: only steer it
            games_start(GAME_MENU, false);
            game_input_t in = {};
            for (int f = 0; f < 300; ++f) {
                in.p[0].y = (f % 20 < 2) ? -1.0f : 0.0f;
                games_frame(&in, DT);
            }
            CHECK(esr_get_error() == ESR_OK && games_current() == GAME_MENU, "menu stays put");
            continue;
        }
        const Workload w = fuzz_game(r.id, r.cpu, fuzz_seconds);
        printf("%-13s %-6s | %7.0f / %6u | %8.0f / %7u | %10u\n", games_name(r.id),
               (r.id == GAME_DRONE || r.id == GAME_REACTOR) ? "1P" : (r.cpu ? "vs CPU" : "2P"),
               w.tris_sum / w.frames,
               w.tris_max, w.px_sum / w.frames, w.px_max, w.calls_max);
    }

    esr_shutdown();
    printf("\n%d checks, %d failures\n", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
