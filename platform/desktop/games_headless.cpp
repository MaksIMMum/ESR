/**
 * games_headless.cpp - plays every ESR Arcade game without a window.
 *
 * Player 1 is driven by a scripted "bot" input, player 2 by the CPU (or by a
 * second script in 2-player mode). Each game runs for a while at a fixed
 * 30 Hz step; a few frames are written as PPM screenshots and every frame is
 * checked for ESR errors. Used as a CI smoke test and for quick previews:
 *
 *   ./build_desktop/esr_games_headless [output_dir] [seconds_per_game] [cores]
 *
 * cores = 2 renders on two threads (auto row split, see games_workers.hpp).
 *
 * Also prints the average CPU time per frame for each game on this machine.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sys/stat.h>

#include "esr/esr.h"
#include "game.h"
#include "games_workers.hpp"

static uint8_t  s_color[GAME_H][GAME_W][3];
static uint16_t s_depth[GAME_H][GAME_W];

static double now_ms() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static bool write_ppm(const char* path) {
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P6\n%d %d\n255\n", GAME_W, GAME_H);
    fwrite(s_color, 1, sizeof(s_color), f);
    fclose(f);
    return true;
}

/** Deterministic wandering stick + periodic button taps. */
static game_stick_t bot_stick(float t, float phase, float tap_period) {
    game_stick_t s;
    s.x = 0.9f * sinf(t * 0.9f + phase) * cosf(t * 0.37f + phase * 2.0f);
    s.y = 0.9f * cosf(t * 0.7f + phase * 1.3f);
    s.down = fmodf(t + phase, tap_period) < 0.08f;
    return s;
}

/** Scripted pilot for the drone: forward + gentle turns, both sticks. */
static game_input_t drone_bot(float t) {
    game_input_t in = {};
    in.p[0].x = 0.35f * sinf(t * 0.6f);  // turn
    in.p[0].y = 0.3f * sinf(t * 0.45f);  // climb / descend
    in.p[1].y = 0.9f;                    // forward
    in.p[1].x = 0.2f * sinf(t * 1.3f);   // strafe
    in.p[1].down = fmodf(t, 5.0f) > 3.5f; // boost now and then
    return in;
}

struct Run {
    game_id_t   id;
    bool        vs_cpu;
    const char* tag;
};

int main(int argc, char** argv) {
    const char* out_dir = (argc > 1) ? argv[1] : "output/desktop/games";
    const float seconds = (argc > 2) ? (float)atof(argv[2]) : 20.0f;
    const int cores = (argc > 3) ? atoi(argv[3]) : 1;
    mkdir("output", 0755);
    mkdir("output/desktop", 0755);
    mkdir(out_dir, 0755);

    const esr_config_t cfg = {&s_color[0][0][0], &s_depth[0][0], GAME_W, GAME_H};
    if (esr_init(&cfg) != ESR_OK || !games_init(&s_color[0][0][0], ESR_FORMAT_RGB888)) {
        fprintf(stderr, "init failed\n");
        return 1;
    }
    static GameWorkers workers;
    if (cores > 1) {
        if (!games_set_workers(cores, GAMES_SPLIT_AUTO, &cfg, ESR_FORMAT_RGB888)) {
            fprintf(stderr, "games_set_workers(%d) failed\n", cores);
            return 1;
        }
        workers.start(cores);
        printf("rendering on %d threads\n", cores);
    }

    const Run runs[] = {
        {GAME_MENU, false, "menu"},
        {GAME_SUMO, true, "sumo_cpu"},     {GAME_SUMO, false, "sumo_2p"},
        {GAME_TANKS, true, "tanks_cpu"},   {GAME_TANKS, false, "tanks_2p"},
        {GAME_HOCKEY, true, "hockey_cpu"}, {GAME_HOCKEY, false, "hockey_2p"},
        {GAME_DRONE, false, "drone"},       {GAME_REACTOR, false, "reactor"},
    };
    const float dt = 1.0f / 30.0f;
    const int frames = (int)(seconds / dt);
    const int shots[] = {20, 45, frames / 3, (2 * frames) / 3, frames - 1};
    int failures = 0;

    printf("ESR Arcade headless run: %d frames per game (%.0f s at 30 Hz), %dx%d\n", frames,
           seconds, GAME_W, GAME_H);
    for (const Run& r : runs) {
        games_start(r.id, r.vs_cpu);
        double cpu_ms = 0.0, worst_ms = 0.0;
        for (int f = 0; f < frames; ++f) {
            const float t = (float)f * dt;
            game_input_t in = {};
            if (r.id == GAME_DRONE) {
                in = drone_bot(t);
            } else if (r.id != GAME_MENU) {
                in.p[0] = bot_stick(t, 0.0f, 1.3f);
                in.p[1] = bot_stick(t, 2.1f, 1.7f);
            } else {
                in.p[0].y = (fmodf(t, 1.0f) < 0.1f) ? -1.0f : 0.0f; // scroll the list
            }
            const double t0 = now_ms();
            workers.frame(&in, dt);
            const double ms = now_ms() - t0;
            cpu_ms += ms;
            if (ms > worst_ms) worst_ms = ms;

            const esr_result_t err = esr_get_error();
            if (err != ESR_OK) {
                fprintf(stderr, "[%s] frame %d: %s\n", r.tag, f, esr_result_string(err));
                ++failures;
                break;
            }
            if (games_current() != r.id) {
                fprintf(stderr, "[%s] frame %d: left the game unexpectedly\n", r.tag, f);
                ++failures;
                break;
            }
            for (int s : shots) {
                if (f == s) {
                    char path[512];
                    snprintf(path, sizeof(path), "%s/%s_%04d.ppm", out_dir, r.tag, f);
                    if (!write_ppm(path)) {
                        fprintf(stderr, "cannot write %s\n", path);
                        ++failures;
                    }
                }
            }
        }
        printf("  %-12s %-6s avg %.2f ms/frame, worst %.2f ms\n", games_name(r.id), r.tag + 0,
               cpu_ms / frames, worst_ms);
    }

    // The "hold both buttons" gesture must bring us back to the menu.
    games_start(GAME_TANKS, true);
    game_input_t both = {};
    both.p[0].down = both.p[1].down = true;
    for (int f = 0; f < 60 && games_current() != GAME_MENU; ++f) workers.frame(&both, dt);
    if (games_current() != GAME_MENU) {
        fprintf(stderr, "exit gesture did not return to the menu\n");
        ++failures;
    }

    esr_shutdown();
    if (failures) {
        fprintf(stderr, "FAILED (%d)\n", failures);
        return 1;
    }
    printf("All games ran cleanly. Screenshots in %s/\n", out_dir);
    return 0;
}
