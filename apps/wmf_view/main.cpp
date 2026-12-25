// wmf-view: P1-C7 viewport host (V0 headless + V1 preview).
//
// The host owns no model state: it builds a ViewSnapshot through
// ViewportAdapter (const Project&), renders on the CPU software path
// (backend "cpu_software" — never a GPU claim), and turns user input into
// camera/selection changes only. Model edits are not possible from here;
// they go through the C5 command layer in wmf-cli / MCP, after which the
// host refreshes its snapshot.
//
// Modes:
//   --headless <project.wmfproj|sample> <outdir>
//       Scripted interaction run (orbit/zoom/pick/select/mode switches),
//       writes PPM+BMP frames and interaction_log.json. Runs anywhere.
//   --smoke <project.wmfproj|sample> <outdir>   (Windows)
//       Opens a real Win32 window, performs the same scripted interaction
//       through the window message loop, captures a window screenshot
//       (BitBlt) plus framebuffer BMP and log, then exits.
//   --gui <project.wmfproj|sample>              (Windows)
//       Interactive window: drag = orbit, wheel = zoom, click = pick face,
//       Ctrl+click = pick vertex, Alt+click = pick edge, keys 1-4 =
//       display modes, R = frame view. Rendering is on-demand: the timer
//       only checks the adapter dirty flag, so idle/minimized windows do
//       no rendering work.
#include "wmf/geometry.hpp"
#include "wmf/project_io.hpp"
#include "wmf/view.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace wmf;
namespace fs = std::filesystem;

static Project make_sample_project() {
  Project p;
  p.name = "c7-sample";
  Mesh box = make_box(2.0, 2.0, 2.0);
  box.name = "box";
  Mesh sphere = make_sphere(1.0, 20, 28);
  sphere.name = "sphere";
  for (auto& v : sphere.positions) v.x += 3.2;
  Material m;
  m.name = "sample";
  m.base_color_factor = {0.85, 0.55, 0.25, 1.0};
  m.color_space_marked = true;
  m.license_spdx = "Apache-2.0";
  p.materials.push_back(m);
  box.material_index = 0;
  sphere.material_index = 0;
  p.meshes.push_back(box);
  p.meshes.push_back(sphere);
  return p;
}

static bool load_project_arg(const std::string& arg, Project& p, std::string& err) {
  if (arg == "sample") { p = make_sample_project(); return true; }
  auto loaded = project_load(arg);
  if (!loaded.ok()) { err = loaded.error.message; return false; }
  p = *loaded.value;
  return true;
}

// Scripted interaction shared by headless and Windows smoke runs. Returns a
// JSON log; frames are written into outdir. Verifies the project hash is
// unchanged by every view operation (red line: view state never pollutes
// the model).
static std::string run_scripted_interaction(ViewportAdapter& adapter, const Project& project,
                                            const fs::path& outdir, bool& ok) {
  ok = true;
  std::string hash_before = project_content_hash(project);
  std::string log = "{\n  \"backend\": \"cpu_software\",\n  \"steps\": [\n";
  auto step = [&](const std::string& name, const RenderStats& st, const std::string& extra) {
    char buf[1024];
    std::snprintf(buf, sizeof(buf),
                  "    {\"step\": \"%s\", \"rendered\": %s, \"frame_ms\": %.3f, \"tier\": %d, "
                  "\"resolution_scale\": %.2f, \"triangles_drawn\": %zu, \"triangles_culled\": %zu, "
                  "\"pixels_covered\": %zu, \"redraw_count\": %llu%s},\n",
                  name.c_str(), st.rendered ? "true" : "false", st.frame_ms, st.tier,
                  st.resolution_scale, st.triangles_drawn, st.triangles_culled,
                  st.pixels_covered, (unsigned long long)adapter.redraw_count(), extra.c_str());
    log += buf;
  };
  RenderStats st;
  adapter.render_now(st);
  step("initial", st, "");
  adapter.framebuffer().write_ppm((outdir / "frame_01_initial.ppm").string());
  adapter.framebuffer().write_bmp((outdir / "frame_01_initial.bmp").string());

  adapter.orbit(45.0, 10.0);
  adapter.render_if_dirty(st);
  step("orbit", st, "");
  adapter.framebuffer().write_ppm((outdir / "frame_02_orbit.ppm").string());

  adapter.zoom(1.6);
  adapter.render_if_dirty(st);
  step("zoom", st, "");

  // Pick at frame center and select the hit face.
  int cx = adapter.framebuffer().width / 2;
  int cy = adapter.framebuffer().height / 2;
  PickResult pick = adapter.pick(cx, cy);
  if (!pick.hit) {  // scan for any hit pixel (robust for sparse frames)
    for (int y = 0; y < adapter.framebuffer().height && !pick.hit; y += 7)
      for (int x = 0; x < adapter.framebuffer().width && !pick.hit; x += 7)
        pick = adapter.pick(x, y);
  }
  std::string pick_extra = ", \"pick_hit\": " + std::string(pick.hit ? "true" : "false");
  if (pick.hit) {
    char buf[256];
    std::snprintf(buf, sizeof(buf), ", \"pick_mesh\": %u, \"pick_face\": %u, \"pick_vertex\": %u",
                  pick.mesh_index, pick.face, pick.nearest_vertex);
    pick_extra += buf;
    Error e = adapter.select_face(pick.mesh_index, pick.face);
    if (!e.ok()) ok = false;
  } else {
    ok = false;
  }
  adapter.render_if_dirty(st);
  step("pick_select_face", st, pick_extra);
  adapter.framebuffer().write_ppm((outdir / "frame_03_selected.ppm").string());

  if (pick.hit) {
    adapter.select_vertex(pick.mesh_index, pick.nearest_vertex);
    adapter.render_if_dirty(st);
    step("select_vertex", st, "");
    adapter.select_edge(pick.mesh_index, pick.nearest_edge[0], pick.nearest_edge[1]);
    adapter.render_if_dirty(st);
    step("select_edge", st, "");
  }

  adapter.set_mode(ViewDisplayMode::Wireframe);
  adapter.render_if_dirty(st);
  step("mode_wireframe", st, "");
  adapter.framebuffer().write_ppm((outdir / "frame_04_wireframe.ppm").string());
  adapter.set_mode(ViewDisplayMode::Normals);
  adapter.render_if_dirty(st);
  step("mode_normals", st, "");
  adapter.set_mode(ViewDisplayMode::UvChecker);
  adapter.render_if_dirty(st);
  step("mode_uv_checker", st, "");
  adapter.set_mode(ViewDisplayMode::Solid);
  adapter.render_if_dirty(st);  // settle the mode change before idle check
  step("mode_solid_settle", st, "");

  // Idle on-demand check: no dirty state -> no redraw work.
  uint64_t redraws_before = adapter.redraw_count();
  auto idle_t0 = std::chrono::steady_clock::now();
  int idle_renders = 0;
  for (int i = 0; i < 1000; ++i) if (adapter.render_if_dirty(st)) ++idle_renders;
  double idle_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - idle_t0).count();
  bool idle_ok = idle_renders == 0 && adapter.redraw_count() == redraws_before;
  if (!idle_ok) ok = false;

  std::string hash_after = project_content_hash(project);
  bool hash_ok = hash_before == hash_after;
  if (!hash_ok) ok = false;
  char tail[1024];
  std::snprintf(tail, sizeof(tail),
                "  ],\n  \"idle_check\": {\"iterations\": 1000, \"renders\": %d, \"wall_ms\": %.3f, \"ok\": %s},\n"
                "  \"project_hash_before\": \"%s\",\n  \"project_hash_after\": \"%s\",\n"
                "  \"project_hash_unchanged\": %s,\n  \"snapshot_hash\": \"%s\",\n"
                "  \"selection_kind\": \"%s\",\n  \"ok\": %s\n}\n",
                idle_renders, idle_ms, idle_ok ? "true" : "false", hash_before.c_str(),
                hash_after.c_str(), hash_ok ? "true" : "false",
                adapter.snapshot().snapshot_hash.c_str(),
                to_string(adapter.selection().kind), ok ? "true" : "false");
  // Remove trailing comma of last step entry.
  size_t pos = log.rfind("},\n");
  if (pos != std::string::npos) log.replace(pos, 3, "}\n");
  log += tail;
  return log;
}

static int run_headless(const std::string& proj_arg, const std::string& outdir_arg) {
  Project p;
  std::string err;
  if (!load_project_arg(proj_arg, p, err)) { printf("error: %s\n", err.c_str()); return 1; }
  fs::path outdir(outdir_arg);
  std::error_code ec;
  fs::create_directories(outdir, ec);
  ViewportAdapter adapter;
  RefreshReport rep;
  Error e = adapter.refresh_from_project(p, rep);
  if (!e.ok()) { printf("error: %s\n", e.message.c_str()); return 1; }
  {
    std::ofstream f(outdir / "v0_snapshot.json", std::ios::binary | std::ios::trunc);
    f << adapter.snapshot().to_json();
  }
  bool ok = false;
  std::string log = run_scripted_interaction(adapter, p, outdir, ok);
  {
    std::ofstream f(outdir / "interaction_log.json", std::ios::binary | std::ios::trunc);
    f << log;
  }
  printf("%s", log.c_str());
  printf("headless interaction %s; snapshot meshes=%zu faces=%zu build_ms=%.3f\n",
         ok ? "OK" : "FAILED", adapter.snapshot().meshes.size(),
         adapter.snapshot().total_faces, rep.build_ms);
  return ok ? 0 : 1;
}

#ifdef _WIN32
namespace {

struct GuiState {
  ViewportAdapter adapter;
  Project project;
  HWND hwnd = nullptr;
  bool dragging = false;
  int last_x = 0, last_y = 0;
  bool minimized = false;
  bool smoke = false;
  fs::path outdir;
  bool smoke_ok = false;
  std::string smoke_log;
};

void blit_framebuffer(HDC hdc, const Framebuffer& fb, int client_w, int client_h) {
  if (fb.width <= 0 || fb.height <= 0) return;
  std::vector<uint8_t> dib(size_t(fb.width) * size_t(fb.height) * 3);
  for (size_t i = 0; i + 2 < fb.rgb.size(); i += 3) {
    dib[i] = fb.rgb[i + 2];
    dib[i + 1] = fb.rgb[i + 1];
    dib[i + 2] = fb.rgb[i];
  }
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = fb.width;
  bi.bmiHeader.biHeight = -fb.height;  // top-down
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 24;
  bi.bmiHeader.biCompression = BI_RGB;
  SetStretchBltMode(hdc, COLORONCOLOR);
  StretchDIBits(hdc, 0, 0, client_w, client_h, 0, 0, fb.width, fb.height, dib.data(), &bi,
                DIB_RGB_COLORS, SRCCOPY);
}

bool save_window_screenshot(HWND hwnd, const fs::path& path) {
  RECT rc;
  if (!GetClientRect(hwnd, &rc)) return false;
  int w = rc.right - rc.left, h = rc.bottom - rc.top;
  if (w <= 0 || h <= 0) return false;
  HDC hdc = GetDC(hwnd);
  HDC mem = CreateCompatibleDC(hdc);
  HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
  HGDIOBJ old = SelectObject(mem, bmp);
  BitBlt(mem, 0, 0, w, h, hdc, 0, 0, SRCCOPY);
  Framebuffer fb;
  fb.resize(w, h);
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = -h;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 24;
  std::vector<uint8_t> bgr(size_t(w) * size_t(h) * 3);
  GetDIBits(mem, bmp, 0, UINT(h), bgr.data(), &bi, DIB_RGB_COLORS);
  for (size_t i = 0; i + 2 < bgr.size(); i += 3) {
    fb.rgb[i] = bgr[i + 2];
    fb.rgb[i + 1] = bgr[i + 1];
    fb.rgb[i + 2] = bgr[i];
  }
  SelectObject(mem, old);
  DeleteObject(bmp);
  DeleteDC(mem);
  ReleaseDC(hwnd, hdc);
  return fb.write_bmp(path.string());
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  GuiState* st = reinterpret_cast<GuiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_CREATE: {
      CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
      SetTimer(hwnd, 1, 16, nullptr);
      return 0;
    }
    case WM_TIMER: {
      if (!st || st->minimized) return 0;  // minimized: no rendering work
      RenderStats stats;
      if (st->adapter.render_if_dirty(stats)) InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC hdc = BeginPaint(hwnd, &ps);
      if (st) {
        RECT rc;
        GetClientRect(hwnd, &rc);
        blit_framebuffer(hdc, st->adapter.framebuffer(), rc.right - rc.left, rc.bottom - rc.top);
      }
      EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_SIZE: {
      if (st) {
        st->minimized = wp == SIZE_MINIMIZED;
        if (!st->minimized) st->adapter.resize(LOWORD(lp), HIWORD(lp));
      }
      return 0;
    }
    case WM_LBUTTONDOWN: {
      if (!st) return 0;
      st->dragging = true;
      st->last_x = LOWORD(lp);
      st->last_y = HIWORD(lp);
      SetCapture(hwnd);
      return 0;
    }
    case WM_MOUSEMOVE: {
      if (!st || !st->dragging) return 0;
      int x = LOWORD(lp), y = HIWORD(lp);
      st->adapter.orbit(double(x - st->last_x) * 0.4, double(y - st->last_y) * 0.4);
      st->last_x = x;
      st->last_y = y;
      return 0;
    }
    case WM_LBUTTONUP: {
      if (!st) return 0;
      bool was_click = std::abs(int(LOWORD(lp)) - st->last_x) < 3 &&
                       std::abs(int(HIWORD(lp)) - st->last_y) < 3;
      st->dragging = false;
      ReleaseCapture();
      if (was_click) {
        RECT rc;
        GetClientRect(hwnd, &rc);
        int cw = rc.right - rc.left, ch = rc.bottom - rc.top;
        int fx = cw > 0 ? int(LOWORD(lp)) * st->adapter.framebuffer().width / cw : 0;
        int fy = ch > 0 ? int(HIWORD(lp)) * st->adapter.framebuffer().height / ch : 0;
        PickResult pick = st->adapter.pick(fx, fy);
        if (pick.hit) {
          if (GetKeyState(VK_CONTROL) & 0x8000)
            st->adapter.select_vertex(pick.mesh_index, pick.nearest_vertex);
          else if (GetKeyState(VK_MENU) & 0x8000)
            st->adapter.select_edge(pick.mesh_index, pick.nearest_edge[0], pick.nearest_edge[1]);
          else
            st->adapter.select_face(pick.mesh_index, pick.face);
        }
      }
      return 0;
    }
    case WM_MOUSEWHEEL: {
      if (st) st->adapter.zoom(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1.12 : 1.0 / 1.12);
      return 0;
    }
    case WM_KEYDOWN: {
      if (!st) return 0;
      switch (wp) {
        case '1': st->adapter.set_mode(ViewDisplayMode::Solid); break;
        case '2': st->adapter.set_mode(ViewDisplayMode::Wireframe); break;
        case '3': st->adapter.set_mode(ViewDisplayMode::Normals); break;
        case '4': st->adapter.set_mode(ViewDisplayMode::UvChecker); break;
        case 'R': {
          Vec3 c{st->adapter.snapshot().bounds_center[0], st->adapter.snapshot().bounds_center[1],
                 st->adapter.snapshot().bounds_center[2]};
          st->adapter.camera().frame_bounds(c, st->adapter.snapshot().bounds_radius);
          st->adapter.orbit(0, 0);  // mark dirty
          break;
        }
        case VK_ESCAPE: DestroyWindow(hwnd); break;
      }
      return 0;
    }
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

void pump_messages(int ms) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  MSG msg;
  while (std::chrono::steady_clock::now() < deadline) {
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    Sleep(5);
  }
}

int run_gui(const std::string& proj_arg, bool smoke, const std::string& outdir_arg) {
  GuiState st;
  std::string err;
  if (!load_project_arg(proj_arg, st.project, err)) { printf("error: %s\n", err.c_str()); return 1; }
  RefreshReport rep;
  Error e = st.adapter.refresh_from_project(st.project, rep);
  if (!e.ok()) { printf("error: %s\n", e.message.c_str()); return 1; }
  st.smoke = smoke;
  st.outdir = outdir_arg;
  if (smoke) { std::error_code ec; fs::create_directories(st.outdir, ec); }

  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSW wc{};
  wc.lpfnWndProc = wnd_proc;
  wc.hInstance = inst;
  wc.lpszClassName = L"wmf_view_window";
  wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
  RegisterClassW(&wc);
  HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"WEFT MODEL FORGE — viewport (CPU path)",
                              WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 960, 720,
                              nullptr, nullptr, inst, &st);
  if (!hwnd) { printf("error: CreateWindow failed (%lu)\n", GetLastError()); return 1; }
  st.hwnd = hwnd;
  ShowWindow(hwnd, SW_SHOW);
  UpdateWindow(hwnd);

  if (smoke) {
    pump_messages(300);
    RenderStats stats;
    st.adapter.render_now(stats);
    InvalidateRect(hwnd, nullptr, FALSE);
    pump_messages(200);
    bool ok = false;
    st.smoke_log = run_scripted_interaction(st.adapter, st.project, st.outdir, ok);
    st.smoke_ok = ok;
    InvalidateRect(hwnd, nullptr, FALSE);
    pump_messages(300);
    bool shot = save_window_screenshot(hwnd, st.outdir / "window_screenshot.bmp");
    st.adapter.framebuffer().write_bmp((st.outdir / "framebuffer_final.bmp").string());
    {
      std::ofstream f(st.outdir / "interaction_log.json", std::ios::binary | std::ios::trunc);
      f << st.smoke_log;
    }
    printf("smoke interaction %s; screenshot %s; backend=cpu_software\n",
           st.smoke_ok ? "OK" : "FAILED", shot ? "saved" : "FAILED");
    DestroyWindow(hwnd);
    pump_messages(100);
    return st.smoke_ok && shot ? 0 : 1;
  }

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return 0;
}

}  // namespace
#endif  // _WIN32

int main(int argc, char** argv) {
  if (argc >= 2 && std::string(argv[1]) == "--headless") {
    if (argc < 4) { printf("usage: wmf-view --headless <project|sample> <outdir>\n"); return 2; }
    return run_headless(argv[2], argv[3]);
  }
#ifdef _WIN32
  if (argc >= 2 && std::string(argv[1]) == "--smoke") {
    if (argc < 4) { printf("usage: wmf-view --smoke <project|sample> <outdir>\n"); return 2; }
    return run_gui(argv[2], true, argv[3]);
  }
  if (argc >= 2 && std::string(argv[1]) == "--gui") {
    if (argc < 3) { printf("usage: wmf-view --gui <project|sample>\n"); return 2; }
    return run_gui(argv[2], false, "");
  }
#else
  if (argc >= 2 && (std::string(argv[1]) == "--smoke" || std::string(argv[1]) == "--gui")) {
    printf("GUI window host is Windows-only in P1-C7; Linux GUI interaction NOT VERIFIED. "
           "Use --headless for scripted interaction evidence.\n");
    return 3;
  }
#endif
  printf("usage:\n  wmf-view --headless <project|sample> <outdir>\n"
         "  wmf-view --smoke <project|sample> <outdir>   (Windows)\n"
         "  wmf-view --gui <project|sample>              (Windows)\n");
  return 2;
}
