/**
 * game.h - ESR Arcade: platform-independent mini-games on top of esr.h.
 *
 * The platform layer (ESP32 app, desktop SDL window, headless test runner)
 * owns the color / depth buffers, calls esr_init() on them, then each frame:
 *
 *   game_input_t in = ...;          // two sticks + two buttons
 *   games_frame(&in, dt_seconds);   // updates the active game and renders it
 *   present(color_buffer);          // push the GAME_W x GAME_H RGB888 frame
 *
 * Rendering goes exclusively through the public C API in esr/esr.h.
 */
#ifndef ESR_GAME_H
#define ESR_GAME_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Logical render resolution of every game (upscaled by the platform). */
#define GAME_W 160
#define GAME_H 160

/** One player's controls: an analog stick and its push button. */
typedef struct game_stick_t {
    float x;    /* -1 = left, +1 = right                      */
    float y;    /* -1 = down (towards the player), +1 = up    */
    bool  down; /* button currently held                      */
} game_stick_t;

/** p[0] = left stick (player 1), p[1] = right stick (player 2). */
typedef struct game_input_t {
    game_stick_t p[2];
} game_input_t;

typedef enum game_id_t {
    GAME_MENU = 0,
    GAME_SUMO,    /* Bumper Sumo   - 2P / vs CPU */
    GAME_TANKS,   /* Tank Duel     - 2P / vs CPU */
    GAME_HOCKEY,  /* Hover Hockey  - 2P / vs CPU */
    GAME_DRONE,   /* Drone Gates   - 1P          */
    GAME_COUNT
} game_id_t;

/** Snapshot of the running game, for tests, telemetry and logging. */
typedef struct game_status_t {
    game_id_t id;
    int       score[2];      /* rounds / hits / goals; DRONE: score[0] = gates passed */
    bool      match_over;    /* a winner is shown (DRONE: course finished)            */
    int       winner;        /* 0 or 1 when match_over, otherwise -1                  */
    uint32_t  triangles;     /* triangles submitted to esr_draw_indexed() last frame  */
    uint32_t  pixels;        /* pixels written by those draws                         */
    uint32_t  draw_calls;    /* esr_draw_indexed() calls last frame                   */
} game_status_t;

/**
 * Initialise the games. color_buffer must be the same RGB888 GAME_W x GAME_H
 * buffer given to esr_init() (the HUD text is drawn straight into it).
 * Returns false if the shared mesh pool could not be allocated.
 */
bool games_init(uint8_t* color_buffer);

/** Jump straight into a game (vs_cpu: player 2 is the computer). */
void games_start(game_id_t id, bool vs_cpu);

/** Advance the active game by dt seconds and render one frame. */
void games_frame(const game_input_t* in, float dt);

/** Fill *out with the state of the running game. */
void games_status(game_status_t* out);

/** Currently running game (GAME_MENU while in the menu). */
game_id_t games_current(void);

/** Human-readable name of a game. */
const char* games_name(game_id_t id);

#ifdef __cplusplus
}
#endif

#endif /* ESR_GAME_H */
