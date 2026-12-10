# libimgui-accesskit

Accessibility and international text rendering for [Dear ImGui](https://github.com/ocornut/imgui) applications on Linux and Windows (C++20), split into three independent CMake targets:

- **`imgui_accesskit::bridge`** (`bridge.h`): immediate-mode bridge to [AccessKit](https://accesskit.dev) (AT-SPI on Linux, UI Automation on Windows). Publishes changed accessibility trees per frame and delivers assistive-technology actions (`kClick`, `kFocus`, `kSetValue`) via SDL events.
- **`imgui_accesskit::text`** (`run_cache.h`, `line_edit.h`): Pango + cairo text shaping and rasterization for complex scripts, bidirectional text, font fallback, and colour emoji, plus a single-line `LineEdit` widget with IME support.
- **`imgui_accesskit::cef`** (`cef_tree.h`): standalone, bounded mirror of Chromium Embedded Framework (CEF) accessibility JSON updates (standard library only).

## Usage

```cmake
add_subdirectory(path/to/libimgui-accesskit ${CMAKE_BINARY_DIR}/imgui-accesskit)
target_link_libraries(app PRIVATE imgui_accesskit::bridge imgui_accesskit::text imgui_accesskit::cef)
```

Toggle modules individually with `IMGUI_ACCESSKIT_BRIDGE`, `IMGUI_ACCESSKIT_TEXT`, and `IMGUI_ACCESSKIT_CEF` (all `ON` by default). On Windows, call `Bridge::start()` on a hidden SDL window (`SDL_WINDOW_HIDDEN`) before showing it.

## Testing

```sh
tools/container.sh tools/gate.sh            # format, build, asan, fuzz, licence
tools/container.sh tools/gate.sh asan       # ASan + UBSan test run only
```

## Reference

See [`docs/reference.md`](docs/reference.md) for full API details, CMake target wiring, CEF JSON parser bounds, platform notes, and fuzz target coverage.

## Security and licence

Report security issues privately as described in [`SECURITY.md`](SECURITY.md). This repository is not accepting pull requests or issues at this time.

MIT ([`LICENSE`](LICENSE)). See [`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md).
