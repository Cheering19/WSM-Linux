# WSML Performance

## Benchmark Environment

Measured on a live Wayland / Hyprland workstation:

- **OS & Kernel:** Omarchy (Arch Linux), Linux `7.2.15-4-omarchy`
- **Compositor:** Hyprland `0.56.2` (dual 4K monitors: `3840×2160@240Hz` + `3840×2160@60Hz`, fractional scale `1.5`)
- **CPU:** AMD Ryzen 9 7950X3D (16 cores / 32 threads)
- **GPU:** NVIDIA GeForce RTX 5090 (32 GB GDDR7, Vulkan `1.4.351`)
- **Storage:** PCIe NVMe SSD (`ext4` / `btrfs`)

---

## Compositor & Vulkan Presentation Benchmarks (`wsml bench`)

WSML's `RootlessCompositor` maintains a persistent `VK_IMAGE_TILING_OPTIMAL` VRAM canvas (`VK_FORMAT_B8G8R8A8_UNORM`) per macOS window. Partial updates upload only the changed bounding rectangle into a host-coherent staging buffer, copy the sub-region into the persistent VRAM canvas, blit VRAM-to-VRAM into the Wayland `VkSwapchainKHR` image (`VK_PRESENT_MODE_MAILBOX_KHR`), and notify Hyprland of exact pixel damage via `wl_surface_damage_buffer`.

| Benchmark (`1920×1080`, 120 frames) | Avg | Median (`p50`) | `p99` | Throughput |
| --- | --- | --- | --- | --- |
| **Live Hyprland Wayland Swapchain — Dirty-rect (`128×64`)** | 5.50 ms | **4.83 ms** | 15.17 ms | **181.7 FPS** |
| **Live Hyprland Wayland Swapchain — Full-frame (`1080p`)** | 7.24 ms | **5.23 ms** | 15.51 ms | **138.1 FPS** |
| **Raw GPU Transfer (`WSML_HEADLESS_COMPOSITOR=1`) — Dirty-rect (`128×64`)** | 1.12 ms | **0.60 ms** | 2.92 ms | **893.9 FPS** |
| **Raw GPU Transfer (`WSML_HEADLESS_COMPOSITOR=1`) — Full-frame (`1080p`)** | 2.11 ms | **2.64 ms** | 3.09 ms | **473.0 FPS** |

You can reproduce these measurements on your own machine with:

```bash
./dist/WSML-x86_64.AppImage bench
WSML_HEADLESS_COMPOSITOR=1 ./dist/WSML-x86_64.AppImage bench
```

---

## Runtime & Lifecycle Characteristics

- **Zero-SSD frame capture:** When `WindowStreamer` switches to fresh QMP `screendump` frames during active typing/clicking, frames are written into `$XDG_RUNTIME_DIR/wsml` (`tmpfs` in RAM on Linux), eliminating SSD write amplification and filesystem latency.
- **Incremental VNC tile stream:** During animations or passive updates, QEMU's localhost-only `-vnc 127.0.0.1:15,display=gfx` stream sends only modified screen tiles directly into `WindowStreamer`'s framebuffer.
- **Persistent SSH control shell:** `WindowStreamer::quick()` keeps a single authenticated `zsh` session open over localhost SSH (`127.0.0.1:2222`), avoiding ~1s SSH handshake overhead when launching apps or syncing clipboards.
- **Warm auto-sleep:** After ~6 minutes with zero open Mac windows and no active installer/setup jobs, `wsmld` issues QMP `stop` to halt all guest vCPUs (0% host CPU usage while keeping macOS warm in RAM). Launching any `.desktop` shortcut issues QMP `cont`, resuming in ~2 seconds.
- **Offline `zstd` disk compaction:** After setup (or when clicking **Free up space** in Settings), `wsmld` zeroes unused guest blocks (`detect-zeroes=on`) and rewrites `disk.qcow2` offline during idle time with `qemu-img convert -c -o compression_type=zstd`, keeping the macOS Tahoe disk around ~18–20 GB.
