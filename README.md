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
