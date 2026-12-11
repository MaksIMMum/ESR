# ESR
Embedded software rasterizer

## Public C API (`include/esr/esr.h`)

`esr.h` is the only header applications need. It is plain C99 (also C11 / C++),
OpenGL-style (one implicit context, state setters, `esr_get_error()`), and the
library allocates nothing: you hand it your own color / depth buffers.

```c
#include "esr/esr.h"

static uint8_t  color[120][160][3];
static uint16_t depth[120][160];

esr_config_t cfg = { &color[0][0][0], &depth[0][0], 160, 120 };
esr_init(&cfg);
esr_set_cull_mode(ESR_CULL_BACK);
esr_set_interp_mode(ESR_INTERP_PERSPECTIVE);

/* every frame */
esr_clear_color(16, 16, 24);
esr_clear_depth(1.0f);
esr_set_mvp(&mvp);                          /* built-in path: esr_vertex_t + MVP */
esr_bind_shaders(NULL, NULL, NULL);         /* or your own vertex / pixel shaders */
esr_bind_vertex_buffer(verts, n_verts, sizeof(esr_vertex_t));
esr_draw_indexed(indices, n_indices);
```

Link against the `esr` static library (`libesr.a`, CMake target `esr`) and `-lm`.
No C++ runtime is required: `tests/test_esr_api.c` is built and linked with the
plain C compiler in CI. A complete example is in `examples/04_c_api/main.c`.

## Global 3D lighting & distance fog

One directional "sun" lights every object drawn through the built-in vertex
path. Face normals are computed automatically per triangle in world space,
`N = normalize((p1 - p0) x (p2 - p0))` (flipped for clockwise-front meshes), so
meshes need no stored normals and react to both the sun direction and their own
rotation. Each face is shaded with `ambient + diffuse * max(0, N . L)`.
Optional linear fog blends far vertices towards the sky color.

```c
esr_light_t sun = { {-0.4f, 0.8f, 0.5f},     /* direction towards the sun */
                    {0.85f, 0.85f, 0.8f},    /* diffuse                   */
                    {0.25f, 0.25f, 0.3f} };  /* ambient                   */
esr_fog_t fog = { 8.0f, 30.0f, {0.55f, 0.70f, 0.90f} }; /* start, end, sky */
esr_set_light(&sun);   /* NULL disables */
esr_set_fog(&fog);     /* NULL disables */

/* per object */
esr_set_model(&model); /* object -> world, used for the normals */
esr_set_mvp(&mvp);     /* proj * view * model                  */
esr_draw_indexed(indices, n_indices);
```

C++ code uses `esr::LightingState` + `esr::draw_mesh_lit()` from
`include/esr/esr_lighting.hpp` (see `main/main.cpp`, `ENABLE_LIGHTING` /
`ENABLE_FOG`). The desktop runner renders a comparison scene to
`output/desktop/lighting_*.ppm`.

## ESR Arcade: mini-games (`games/`)

Four small 3D games built only on the public `esr.h` API, made for the
two-joystick ESP32-S3 board. Each game renders at 160x160, and the display
driver upscales the frame to 240x240.

The screen runs in landscape (320x240) with the frame centered, and the sticks
are rotated to match. Set `GAME_ROTATION` in `main/games_main.cpp`: 0 =
portrait, 1 = landscape (default), 2 = portrait upside down, 3 = landscape the
other way. If the picture is upside down for how you hold the board, use 3.
Keep the sticks untouched at power-on, because that's when their centers are
calibrated.

| Game | Players | Controls |
|---|---|---|
| **Bumper Sumo**: push the rival car off a shrinking ring, best of 5 rounds | 2P / vs CPU | stick = drive, button = dash |
| **Tank Duel**: shells bounce off walls twice, first to 5 hits | 2P / vs CPU | stick = drive + aim, button = fire |
| **Hover Hockey**: air hockey, first to 5 goals | 2P / vs CPU | stick = mallet, button = power strike |
| **Drone Gates**: race through 8 gates in a foggy forest | 1P | left = climb/turn, right = fly/strafe, R button = boost, L button = respawn |

Player 1 uses the left stick and button, player 2 the right ones. In the menu,
push a stick left or right to switch a game between **2P** and **VS CPU**.
Hold **both buttons** for about 1 s to go back to the menu from any game.

```bash
# ESP32-S3
pio run -e games -t upload -t monitor

# Desktop: playable window (needs SDL2: sudo apt install libsdl2-dev)
cmake -B build_desktop -DESR_BUILD_DESKTOP=ON && cmake --build build_desktop -j
./build_desktop/esr_games          # P1: WASD + Space, P2: arrows + Enter, or a gamepad

# Desktop: headless run of every game (CI smoke test), writes PPM screenshots
./build_desktop/esr_games_headless output/desktop/games 20

# Desktop: gameplay tests (CPU wins, scoring, gates, menu, random-input invariants)
./build_desktop/test_games 60

# ESP32-S3: on-device benchmark, prints real FPS per game over serial, then plays
pio run -e games_bench -t upload -t monitor
```

On the ESP32 the display link sets a ceiling. A 240x240 RGB565 frame at the
80 MHz SPI clock (`ST7789_SPI_CLOCK_HZ`) takes about 11.5 ms to send, so the
panel tops out at about 85 FPS. Rendering overlaps with that transfer. If your
panel shows noise at 80 MHz, build with `-DST7789_SPI_CLOCK_HZ=60000000`.

Layout: `games/game.h` is the platform interface: one input struct and
`games_frame()`. `games/engine.*` is a small shared engine: mesh builder,
camera, HUD text, particles. Each game lives in one file
(`sumo.cpp`, `tanks.cpp`, `hockey.cpp`, `drone.cpp`), and `menu.cpp` is the
game selection screen. To add a game, write a `GameDef` with
enter/update/render functions and register it in `games/games.cpp`.
