# ESR Final Demo & Polish Task List

Ordered checklist of tasks required to complete the post-presentation engine upgrades and the interactive dual-joystick 3D demo on ESP32-S3 + ST7789.

---

## 1. Display Performance: Double Buffering & Async SPI DMA
- [ ] **Non-blocking SPI DMA (`platform/esp32/st7789.c`)**: Replace blocking `spi_device_polling_transmit()` with queued async DMA transactions (`spi_device_queue_trans` with ping-pong line buffers, or a dedicated display flush task pinned to **ESP32-S3 Core 1**).
- [ ] **Front / Back Framebuffer Swap**: Allocate two `160x120` color buffers (`fb[0]`, `fb[1]`) + one 16-bit depth buffer inside Fast Internal SRAM (~153 KB total) so **Core 0** rasterizes frame $N+1$ while **Core 1 / DMA** streams frame $N$ to the display (`Present` stall drops to ~0 ms).
- [ ] *(Optional)* **Fast On-the-Fly Screen Upscale**: Scale `160x120` -> `240x180` (or `240x240`) during the RGB888-to-RGB565 DMA line conversion so the viewport fills the ST7789 screen at 45–60 FPS without needing PSRAM.
  1. CPU Cores vs. Hardware DMA

  On your ESP32-S3:

  • Core 0 (CPU): Runs your normal single-threaded loop (Clear
  → Geometry → Raster). Nothing in your graphics engine
  changes.
  • GDMA Controller (Dedicated Silicon Hardware, NOT a CPU
  core): A built-in hardware circuit whose only job is to read
  an array in RAM and push bits out of the SPI pins at 40 MHz
  completely on its own, using 0% CPU.

  Right now, platform/esp32/st7789.c:33 calls
  spi_device_polling_transmit(), which tells the DMA hardware
  "send these pixels, and freeze the CPU until every last bit
  finishes going over the wire" (~8 ms wasted doing nothing
  every frame).
  ──────
  2. The Simplest Way to Do Double Buffering (Zero Extra
  Threads, Zero Mutexes!)

  You don't even need to touch Core 1 or write multi-threaded
  FreeRTOS code! Because your engine renders into an RGB888
  buffer (fb) and the screen wants an RGB565 buffer (dma_buf),
  you naturally get two separate buffers (Back and Front):

    CPU (Core 0):   [ Rasterize Frame 1 into fb ] ──(0.4ms
    copy)──> [ Rasterize Frame 2 into fb ] ──>
                                                         │
    SPI DMA (HW):
                                           └──────────[
    Streams dma_buf to Screen (7.7ms) ]

          (Happens 100% in parallel!)

  The entire algorithm in st7789.c is literally 4 steps:

  1. Wait if previous DMA is still busy (1 line):
  if (dma_busy) spi_device_get_trans_result(s_spi, &ret,
  portMAX_DELAY);
  (If rendering Frame 2 took ≥ 7.7 ms, DMA already finished in
  the background, so this returns in 0.001 ms!)
  2. Copy & Convert fb (RGB888) → dma_buf (RGB565) in SRAM
  (~0.4 ms).
  3. Set LCD window (lcd_set_window, takes 0.005 ms).
  4. Fire-and-forget async DMA (1 line):
  spi_device_queue_trans(s_spi, &dma_trans, portMAX_DELAY);
  (Returns immediately, and the hardware DMA streams all 38,
  400 bytes to the screen in the background while your
  while(1) loop moves straight on to rendering the next
  frame!)
  ──────
  3. How Difficult Is This in Practice?

  • Lines of code: ~40 lines inside platform/esp32/st7789.c
  (changing max_transfer_sz to 160 * 120 * 2, allocating one
  persistent 38.4 KB MALLOC_CAP_DMA buffer, and replacing
  spi_device_polling_transmit with spi_device_queue_trans).
  • Threads / Semaphores / Core 1 needed: None. Zero
  concurrency bugs, zero mutexes, zero race conditions—because
  the CPU only writes to dma_buf right after
  spi_device_get_trans_result confirms DMA is idle.
  • Speedup: Cuts CPU Present time from ~8.1 ms down to ~0.4
  ms (saving ~7.7 ms every single frame!).

---

## 2. Global 3D Lighting
- [ ] **Global Lighting State / Shader**: Implement a single global directional light (`light_dir`, `ambient`, `diffuse`) via `esr_set_light()` + `esr_set_model()` in `include/esr/esr.h` (or a shared global vertex lighting shader).
- [ ] **Surface Normals**: Auto-compute triangle face normals `(p1 - p0) x (p2 - p0)` in world space (or export vertex normals in `tools/obj2header.py`) so all rendered objects (`car`, `drone`, props, and terrain) react dynamically to sun direction and object rotation.
- [ ] *(Optional)* **Distance Fog**: Blend distant geometry toward the sky background color near the far plane so procedural terrain chunks fade smoothly at the horizon.

---

## 3. Dual-Joystick Input Driver
- [ ] **ESP32 Joystick Driver (`platform/esp32/joystick.h`, `platform/esp32/joystick.c`)**:
  - Configure ESP-IDF `adc_oneshot` for the **4 analog axes** (`J1_X`, `J1_Y`, `J2_X`, `J2_Y`) and GPIO internal pull-ups for the **2 push buttons** (`J1_SW`, `J2_SW`).
  - Implement boot-time center calibration, deadzone filtering (prevent drift), low-pass smoothing, and button edge/debounce detection.
- [ ] **Desktop Input Parity (`platform/desktop/viewer.cpp`)**: Map WASD + Arrow keys / Mouse to the exact same `InputState` structure so teammates can develop and test the full demo natively on PC without hardware attached.

---

## 4. Procedural Terrain & Multi-Object Demo / Mini-Game
- [ ] **Use Public C API (`include/esr/esr.h`)**: Drive the final demo loop through `esr.h` (`esr_init`, `esr_clear_*`, `esr_bind_vertex_buffer`, `esr_draw_indexed`) to showcase `REQ-8` in production.
- [ ] **Infinite Procedural Terrain**:
  - Build a sliding $16 \times 16$ grid (`512` triangles) moving seamlessly ahead of the player/camera.
  - Compute deterministic heights `y = height_fn(world_x, world_z)` (fast 2D value noise / layered sines) and height-based biome vertex colors (water -> grass -> rock -> snow peaks).
- [ ] **Multi-Object Scene & Gameplay Loop**:
  - **Player Object**: Render the Drone (low-poly ~150-tri gameplay mesh or `car.h`) flying/driving over terrain with pitch/roll banking driven by **Joystick 1**.
  - **Instanced World Props**: Render 5–10 obstacles / collectibles (floating rings/gates, low-poly trees/pyramids) anchored to terrain heights ahead; add simple radius collision check to increment an on-screen HUD score.
- [ ] **Interactive Controls & Live Defense Toggles**:
  - **Joystick 1**: Steer / pitch / roll player object.
  - **Joystick 2**: Orbit 3D chase camera (or rotate the sun light vector in real time).
  - **Button 1**: Live-cycle pipeline states (`Lit Solid` -> `Flat` -> `Wireframe` -> `Backface Cull Toggle`).
  - **Button 2**: Switch between **Procedural Terrain Game Mode** and **Model Stress-Test Mode** (spinning 1,264-triangle `drone.h` / `car.h`) + HUD toggle.

---

## 5. Final Verification, Benchmarks & Repo Wrap-Up
- [ ] **Before / After Benchmark Table**: Record FPS and `Present` time before vs. after Double Buffering, Internal SRAM vs. Octal PSRAM timings, and triangle throughput for the final defense.
- [ ] **Documentation & Issue Cleanup**: Update `README.md` with hardware wiring pinout (ST7789 + Dual Joysticks), Desktop & ESP32 build instructions, and a C API quick-start snippet;
