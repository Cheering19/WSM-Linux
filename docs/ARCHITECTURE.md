# WSML Architecture

WSML (**Subsystem for macOS on Linux**) preserves the zero-guest-modification philosophy of original WSM while replacing every Windows-specific host layer (WHPX, Direct3D 11 / DirectComposition, WASAPI, Win32 / WebView2, Explorer `.lnk` shortcuts) with native Linux equivalents tailored for Wayland, Hyprland, and Arch/Omarchy.

```mermaid
flowchart TD
    UI["wsml-manager (GTK3 + WebKitGTK 4.1)"] -->|HTTP 127.0.0.1:17421| Daemon["wsmld (Runtime & App Daemon)"]
    Launcher["wsmllaunch / XDG .desktop & MIME"] -->|HTTP 127.0.0.1:17421| Daemon
    CLI["wsml CLI"] --> Core["wsm-core (KVM / udmabuf / Vulkan Prober & AF_UNIX QMP)"]

    Daemon --> RtHost["RuntimeHost (reims-ctl + QEMU KVM Lifecycle)"]
    Daemon --> Streamer["WindowStreamer (JXA Window Tracker + VNC/QMP Frame Cropper)"]
    Daemon --> Comp["RootlessCompositor (Wayland xdg-shell + Vulkan B8G8R8A8_UNORM)"]
    Daemon --> Services["ClipboardBridge (ext-data-control-v1) · AudioBridge (PipeWire) · WebDavServer (~/Linux)"]

    RtHost -->|KVM + memory-backend-memfd| QEMU["Custom QEMU 11.1 (reims-graphics-pci + virtio-sound-pci)"]
    QEMU -->|Metal API -> Vulkan 1.3+| GPU["Host Discrete GPU (NVIDIA / AMD RADV)"]
    Comp -->|VK_KHR_wayland_surface + wp_viewporter| Hyprland["Hyprland / Wayland Compositor"]
```

---

## Subsystem Mapping (Windows WSM → Linux WSML)

| Layer | Original Windows WSM | Linux WSML |
| --- | --- | --- |
| **Hypervisor** | Windows Hypervisor Platform (`WinHvPlatform.dll`, `-accel whpx`) | Linux KVM (`/dev/kvm` VM+vCPU ioctl probe, `-accel kvm`, `memory-backend-memfd,share=on`) |
| **Metal vGPU** | `reims-vgpu` (`VK_KHR_external_memory_win32`, `REIMS_VGPU_WINDOW=0`) | `reims-vgpu` (`VK_KHR_external_memory_fd`, `VK_EXT_external_memory_dma_buf`, `/dev/udmabuf`, `REIMS_VGPU_WINDOW=0`) |
| **Rootless Windows** | Win32 `WS_POPUP` + Direct3D 11 + `IDCompositionTarget` | Wayland `xdg_toplevel` / `xdg_popup` + `VK_KHR_wayland_surface` (`VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR`) |
| **HiDPI Scaling** | `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)` | `wp_fractional_scale_v1` + `wp_viewporter` |
| **Window Icons** | `.icns` → `.ico` (`WM_SETICON`) + AppUserModelID | `.icns` → `.png` + `xdg_toplevel_icon_v1` (`memfd` SHM) + `xdg_toplevel_set_app_id("wsml.app.<id>")` before the first surface commit |
| **Input Mapping** | Win32 `VK_*` → QEMU QKeyCode (`VK_CONTROL` → `meta_l`) | Wayland `wl_keyboard` Linux evdev `KEY_*` → QKeyCode (`KEY_LEFTCTRL` → `meta_l`, `KEY_LEFTMETA` → `ctrl`) |
| **Clipboard** | Win32 `AddClipboardFormatListener` | Wayland `ext_data_control_manager_v1` (with `wl-copy` / `wl-paste` fallback) ↔ macOS `NSPasteboard` / `pbcopy` |
| **Audio** | WASAPI (`IMMDeviceEnumerator`) | QEMU `-audiodev pipewire` (`virtio-sound-pci`) + `libpulse-simple` float32 PipeWire bridge |
| **Host Drive Share** | Localhost WebDAV (`C:\`, `D:\`) mounted at `~/Windows` | Localhost WebDAV (`~/Linux/Home`, `~/Linux/Shared`, `~/Linux/Mounts`, dot-secret filtered) mounted at `~/Linux` |
| **Desktop Shortcuts** | Start Menu & Desktop `.lnk` + `HKCU\Software\Classes` | `~/.local/share/applications/wsml.app.<id>.desktop` + Shared MIME-info XML (`wsml-macos.xml`) |
| **Manager GUI** | Win32 DWM Mica + Edge WebView2 | GTK3 + WebKitGTK (`webkit2gtk-4.1`) with native Wayland URI drag-and-drop & XDG Portal file chooser |
| **Distribution** | Inno Setup `WSM-Setup.exe` | Self-contained `dist/WSML-x86_64.AppImage` |

---

## Key Design Details

1. **Short Runtime Socket Paths (`$XDG_RUNTIME_DIR/wsml`):**
   Linux `AF_UNIX` `sockaddr_un::sun_path` has a strict 108-byte limit. Regardless of how deeply nested `$WSML_ROOT` is on disk, WSML places high-frequency input (`wsml-in.sock`), capture (`wsml-cap.sock`), and RAM-backed `screendump` PPM buffers inside `$XDG_RUNTIME_DIR/wsml` (`chmod 0700`).
2. **Thread-Safe Wayland + Vulkan Presentation:**
   `RootlessCompositor` never holds a `wl_display_prepare_read` lock across blocking `poll()` intervals, preventing deadlocks when Vulkan Wayland drivers (such as NVIDIA's `VK_KHR_wayland_surface` implementation) issue internal `wl_display_roundtrip_queue` calls during `vkCreateSwapchainKHR` or `vkQueuePresentKHR`.
3. **Corner Anti-Aliasing & Occlusion Masking:**
   `WindowStreamer` crops each window from the hidden guest desktop (set to a known flat backdrop RGB `(18, 20, 22)`), masks overlapping foreign windows using settled clean-frame history, and un-blends corner pixels into premultiplied BGRA alpha so macOS rounded corners composite cleanly over any Hyprland wallpaper or tiled window.
4. **Driver-Clean AppImage Layout:**
   `WSML-x86_64.AppImage` bundles all WSML binaries, `reims-ctl`, `reims-util`, custom QEMU (`qemu-system-x86_64`, `qemu-system-aarch64`, `qemu-img`, `reims-vgpu-compile`), EDK2 UEFI firmwares, `ambrosia`, and QEMU's optional leaf `.so` libraries (`$APPDIR/usr/lib` appended *after* host library paths), while never bundling `glibc`, `libvulkan`, `libwayland`, `libGL`/`libEGL`, or PipeWire client libraries so host GPU and Wayland drivers always match the running kernel.

5. **Application Identity in the Linux Dock**
   A Mac app's Wayland ID matches the basename of its `.desktop` entry. Desktop shells can read the entry's PNG through XDG, and Wayland compositors can use the icon attached to the toplevel. Launchers for an isolated WSML runtime can keep `WSML_ROOT` private while using the session's `XDG_DATA_HOME`. Set `WSML_DESKTOP_LAUNCHER` to an executable that accepts `--launch <bundle-id>` when app shortcuts must start through that wrapper.
