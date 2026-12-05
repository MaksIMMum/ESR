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
