// ui_render_compare: the proof for render_gpu.cpp, the menus' renderer on ps3recomp's GPU layer. The menus' pages are
// drawn on one D3D12 device by the legacy renderer (render_d3d12.cpp, ui::d3d12::create) and by render_gpu.cpp three
// times: over the same D3D12 objects (ui::gpu::create_d3d12, what DES_UI_RENDER=gpu runs on legacy), on a device of the
// layer's own with the back buffers named as its textures (ui::gpu::create), and on that device as the core's overlay
// v2 drives it (ui::gpu::create_core: the recorder handed in, submitted after the frame, flushed for a read back, what
// the d3d12 and vulkan routes run); and by the legacy renderer once more, a control. One stream of RmlUi calls feeds
// them all (a tee), and their pictures are compared byte for byte after every frame, on 8-bit (SDR) and FP16 scRGB
// (HDR) back buffers; at each page's end their read_backs too. Each renderer's D3D12 command list calls are counted
// per page as well (ui_render_compare_hooks.c): they should be the same (but gpu-core's resets and closes, the
// core's).
// In a build on a runtime with the Vulkan backend (URC_VULKAN), render_gpu.cpp draws the same pages a fifth time, as
// the core's overlay on a Vulkan device (vk-core), into textures of that device: with --vk DIR, each page's last
// picture of today's renderer and of vk-core go to DIR/d3d12 and DIR/vk (BMP, HDRP for FP16), for
// tools/des/halimg.py --mode vk; RSX_VK_VALIDATION=1 (and the layer, VK_ADD_LAYER_PATH) checks it, and any message of
// the validation layer fails the run.
//
//   ui_render_compare [--warp] [--frames N] [--bmp DIR] [--scratch DIR] [--page NAME] [--probe X Y] [--verbose]
//                     [--vk DIR | --no-vk]
//
// --warp: WARP, D3D12's software adapter, instead of the default GPU. --frames: frames a page (24). --bmp: each page's
// last picture as a BMP file there (today's renderer's, and another's where it differs). --scratch: the folder for
// the settings and data the UI writes (default %TEMP%\ui_render_compare), so the player's are never touched. With
// PS3_VFS_ROOT naming the game's folder, as for a run, also a page with the game's models (docs/112).
// --page: only the pages whose names hold NAME. --probe: one pixel's bytes in each frame, from every renderer.
// --verbose: the first bytes that differ in each frame.
// Exit code 0: every picture and count the same; 1: one differs; 2: it could not run.
#include "controls_page.hpp"
#include "coop_page.hpp"
#include "crash_dialog.hpp"
#include "coop_window.hpp"
#include "host.hpp"
#include "looks.hpp"
#include "menu_shell.hpp"
#include "menu_pages.hpp"
#include "mods_limits.hpp"
#include "mods_page.hpp"
#include "osk_window.hpp"
#include "overlay.hpp"
#include "players_page.hpp"
#include "players_state.hpp"
#include "prelaunch.hpp"
#include "renderer.hpp"
#include "report.hpp"
#include "report_ack.hpp"
#include "sha256.hpp"
#include "settings.hpp"
#include "settings_catalog.hpp"
#include "settings_page.hpp"
#include "setup_screens.hpp"
#include "souls_model.hpp"
#include "trophies_page.hpp"
#include "trophy_set.hpp"
#include "ui.hpp"
#include "updates.hpp"

#include "gpu.h"
#include "gpu_shader.h"
#include "gpu_vt_cmd.h"
#include "ui_render_compare_hooks.h"

#include "../../des_seamless.h"
#include "../../des_seamless_roster.h"

#include <RmlUi/Core.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

// settings.cpp and report.cpp set variables through the game's getenv cache (boot_main.cpp); here, the process's.
extern "C" void ps3_setenv(const char* name, const char* value) {
    _putenv_s(name, value ? value : "");
}

namespace des::seamless {
void set_test_status(const Status& s);  // ui_render_compare_stubs.cpp: what status() and mode() give
void set_test_session(const std::vector<SessionPlayer>& players, int seconds);  // and what session_players() gives
}

namespace {

// The last is today's renderer once more, a control: where it differs from the first, the device draws the same
// calls differently (some GPUs do, by one step at a few pixels), so a difference there is not render_gpu.cpp's.
// kRenderers draw on the D3D12 device; vk-core (kVk), when there is one, after them on its Vulkan device.
constexpr int kRenderers = 5, kCore = 3, kControl = 4, kVk = 5;
const char* const kRendererName[kRenderers + 1] = {"d3d12", "gpu", "gpu-dev", "gpu-core", "d3d12-again", "vk-core"};

#if defined(URC_VULKAN)
extern "C" volatile uint32_t gpu_vk_n_validation_all;  // gpu_vk.c: the validation layer's messages, every device
#endif

template <typename T>
void release(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

// ---- The device, and the test's own commands (backgrounds, read backs), on the renderers' queue ----

struct Device {
    ID3D12Device* dev = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    ID3D12CommandAllocator* alloc = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Fence* fence = nullptr;
    uint64_t value = 0;

    bool create(bool warp, std::string& name) {
        IDXGIFactory4* factory = nullptr;
        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) return false;
        IDXGIAdapter1* adapter = nullptr;
        if (warp) {
            factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter));
        } else {
            IDXGIFactory6* f6 = nullptr;
            if (SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&f6)))) {
                f6->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
                f6->Release();
            }
            if (!adapter) factory->EnumAdapters1(0, &adapter);
        }
        factory->Release();
        if (!adapter) return false;
        DXGI_ADAPTER_DESC1 ad{};
        adapter->GetDesc1(&ad);
        char buf[256];
        WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, buf, sizeof buf, nullptr, nullptr);
        name = buf;
        const HRESULT hr = D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev));
        adapter->Release();
        if (FAILED(hr)) return false;
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        return SUCCEEDED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) &&
               SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) &&
               SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, IID_PPV_ARGS(&list))) &&
               SUCCEEDED(list->Close()) && SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    }
    void destroy() {
        wait();
        release(fence);
        release(list);
        release(alloc);
        release(queue);
        release(dev);
    }
    void wait() {
        if (fence && fence->GetCompletedValue() < value) fence->SetEventOnCompletion(value, nullptr);
    }
    ID3D12GraphicsCommandList* begin() {
        wait();
        alloc->Reset();
        list->Reset(alloc, nullptr);
        return list;
    }
    void submit() {
        list->Close();
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        queue->Signal(fence, ++value);
    }
    ID3D12Resource* texture(int w, int h, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = UINT64(w);
        d.Height = UINT(h);
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.Format = format;
        d.SampleDesc.Count = 1;
        d.Flags = flags;
        ID3D12Resource* r = nullptr;
        dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r));
        return r;
    }
    ID3D12Resource* buffer(D3D12_HEAP_TYPE heap, UINT64 size, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = heap;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = size;
        d.Height = 1;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* r = nullptr;
        dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r));
        return r;
    }
};

void barrier(ID3D12GraphicsCommandList* l, ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    l->ResourceBarrier(1, &b);
}

uint16_t to_half(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    const uint32_t sign = (x >> 16) & 0x8000u;
    const int e = int((x >> 23) & 0xFF) - 127 + 15;
    const uint32_t m = x & 0x7FFFFFu;
    if (e <= 0) return uint16_t(sign);
    if (e >= 31) return uint16_t(sign | 0x7C00u);
    return uint16_t(sign | uint32_t(e) << 10 | (m + 0x1000u) >> 13);
}

// One size and format of back buffer: one for each renderer, the background copied into them before each frame, and
// a readback buffer for each.
struct Targets {
    int w = 0, h = 0;
    bool hdr = false;
    ID3D12Resource* background = nullptr;
    ID3D12Resource* target[kRenderers] = {};
    ID3D12Resource* readback[kRenderers] = {};
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT64 bytes = 0;
    std::vector<uint8_t> bg;  // the background's bytes, as read back

    bool create(Device& d, int width, int height, bool half) {
        w = width;
        h = height;
        hdr = half;
        const DXGI_FORMAT format = half ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
        background = d.texture(w, h, format, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        for (int i = 0; i < kRenderers; i++) {
            target[i] = d.texture(w, h, format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
            if (!target[i]) return false;
        }
        const D3D12_RESOURCE_DESC desc = target[0]->GetDesc();
        UINT rows = 0;
        UINT64 row = 0;
        d.dev->GetCopyableFootprints(&desc, 0, 1, 0, &fp, &rows, &row, &bytes);
        for (int i = 0; i < kRenderers; i++) {
            readback[i] = d.buffer(D3D12_HEAP_TYPE_READBACK, bytes, D3D12_RESOURCE_STATE_COPY_DEST);
            if (!readback[i]) return false;
        }
        // The background: a gradient with a checker, so the UI's blending over a picture shows (HDR: up to 1.5).
        ID3D12Resource* upload = d.buffer(D3D12_HEAP_TYPE_UPLOAD, bytes, D3D12_RESOURCE_STATE_GENERIC_READ);
        if (!background || !upload) return false;
        uint8_t* p = nullptr;
        upload->Map(0, nullptr, reinterpret_cast<void**>(&p));
        for (int y = 0; y < h; y++) {
            uint8_t* row_p = p + size_t(fp.Footprint.RowPitch) * size_t(y);
            for (int x = 0; x < w; x++) {
                const float r = float(x) / float(w), g = float(y) / float(h);
                const float b = ((x / 32 + y / 32) % 2) ? 0.75f : 0.25f;
                if (half) {
                    const uint16_t v[4] = {to_half(r * 1.5f), to_half(g), to_half(b), to_half(1.f)};
                    std::memcpy(row_p + size_t(x) * 8, v, 8);
                } else {
                    const uint8_t v[4] = {uint8_t(r * 255.f), uint8_t(g * 255.f), uint8_t(b * 255.f), 255};
                    std::memcpy(row_p + size_t(x) * 4, v, 4);
                }
            }
        }
        upload->Unmap(0, nullptr);
        ID3D12GraphicsCommandList* l = d.begin();
        D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
        dst.pResource = background;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.pResource = upload;
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = fp;
        l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        barrier(l, background, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
        d.submit();
        d.wait();
        upload->Release();
        std::vector<uint8_t> all[kRenderers];
        fill(d);
        read(d, all);
        bg = std::move(all[0]);
        return true;
    }
    void destroy(Device& d) {
        d.wait();
        release(background);
        for (int i = 0; i < kRenderers; i++) {
            release(target[i]);
            release(readback[i]);
        }
    }
    void fill(Device& d) {
        ID3D12GraphicsCommandList* l = d.begin();
        for (ID3D12Resource* t : target) {
            barrier(l, t, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyResource(t, background);
            barrier(l, t, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
        }
        d.submit();
    }
    // Every renderer's picture as it is now, rows packed: w * h * (4 or 8) bytes each.
    void read(Device& d, std::vector<uint8_t> (&out)[kRenderers]) {
        ID3D12GraphicsCommandList* l = d.begin();
        for (int i = 0; i < kRenderers; i++) {
            barrier(l, target[i], D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
            dst.pResource = readback[i];
            dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            dst.PlacedFootprint = fp;
            src.pResource = target[i];
            src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            barrier(l, target[i], D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        }
        d.submit();
        d.wait();
        const size_t row = size_t(w) * (hdr ? 8 : 4);
        for (int i = 0; i < kRenderers; i++) {
            out[i].resize(row * size_t(h));
            uint8_t* p = nullptr;
            const D3D12_RANGE all{0, size_t(bytes)};
            if (FAILED(readback[i]->Map(0, &all, reinterpret_cast<void**>(&p)))) {
                out[i].clear();
                continue;
            }
            for (int y = 0; y < h; y++) std::memcpy(out[i].data() + row * size_t(y), p + size_t(fp.Footprint.RowPitch) * size_t(y), row);
            const D3D12_RANGE none{0, 0};
            readback[i]->Unmap(0, &none);
        }
    }
};

// ---- The core's side of overlay v2 (rsxc_api.inc's overlay_gpu_frame), for a create_core renderer ----

// Per frame a recorder of two slots of its own (the GPU past the slot's last use first), handed to the renderer in a
// CoreFrame, and ended and submitted once the frame is drawn; flush submits and waits, and opens the slot again. Its
// own D3D12 calls count for no renderer (they are the core's). whole: open across the frame's ui::update and
// host::render, as des_ui's frame_gpu has it; otherwise only from begin_frame to end_frame, so the images RmlUi makes
// in its update come with no recorder (render_gpu.cpp's deferred uploads).
struct CoreSide {
    gpu_device* dev = nullptr;
    uint32_t slot0 = 0;
    bool whole = false;
    ui::gpu::CoreFrame cf;
    uint32_t target = 0, format = 0;  // the frame's image, set for each page
    int w = 0, h = 0;
    gpu_fence fence[2] = {};
    int slot = 0;

    void begin() {
        const int who = g_urc_who;
        g_urc_who = -1;
        slot = (slot + 1) % 2;
        wait(fence[slot]);
        cf.cmd = gpu_cmd_begin(dev, slot0 + uint32_t(slot));
        cf.target = target;
        cf.format = format;
        cf.width = w;
        cf.height = h;
        cf.serial++;
        cf.flush = flush;
        cf.ctx = this;
        g_urc_who = who;
    }
    void end() {
        const int who = g_urc_who;
        g_urc_who = -1;
        if (cf.cmd) fence[slot] = submit();
        cf.cmd = nullptr;
        g_urc_who = who;
    }
    gpu_fence submit() {
        gpu_cmd_end(dev, cf.cmd);
        gpu_submit_desc how{};
        how.flags = GPU_SUBMIT_SIGNAL;
        return gpu_submit(dev, &cf.cmd, 1, &how);
    }
    void wait(gpu_fence f) const {
        if (f) gpu_fence_wait(dev, f, 10000);
    }
    static gpu_cmd* flush(void* ctx) {
        auto* c = static_cast<CoreSide*>(ctx);
        const int who = g_urc_who;
        g_urc_who = -1;
        const gpu_fence f = c->submit();
        c->wait(f);
        c->cf.cmd = gpu_cmd_begin(c->dev, c->slot0 + uint32_t(c->slot));
        g_urc_who = who;
        return c->cf.cmd;
    }
};

// ---- One stream of RmlUi calls to every renderer ----

// Each renderer's handle for one of RmlUi's (geometry, a texture, a filter, a shader).
struct Handles {
    uintptr_t h[kRenderers + 1] = {};
};

class Tee final : public ui::Renderer, public Rml::RenderInterface {
public:
    std::vector<std::unique_ptr<ui::Renderer>> renderers;
    void* targets[kRenderers + 1] = {};   // this frame's back buffer of each
    CoreSide* core[kRenderers + 1] = {};  // the core's side of a create_core renderer (its back buffer the CoreFrame)
    std::function<void(Tee&)> before_end;  // draws between the context's Render and end_frame (the models page)
    int mismatches = 0;                    // calls whose results differed between the renderers

    Rml::RenderInterface* rml() override { return this; }
    bool begin_frame(void*, unsigned index, int width, int height) override {
        bool ok = true;
        each([&](int i, ui::Renderer& r) {
            if (core[i] && !core[i]->whole) core[i]->begin();
            ok = r.begin_frame(core[i] ? &core[i]->cf : targets[i], index, width, height) && ok;
        });
        return ok;
    }
    void end_frame() override {
        if (before_end) before_end(*this);
        each([&](int i, ui::Renderer& r) {
            r.end_frame();
            if (core[i] && !core[i]->whole) core[i]->end();
        });
    }
    // A renderer's read back of its picture, as the core lets one run (inside a frame of its own).
    bool read_one(int i, int width, int height, std::vector<unsigned char>& rgba) {
        if (!core[i]) return renderers[size_t(i)]->read_back(targets[i], 0, width, height, rgba);
        core[i]->begin();
        const bool ok = renderers[size_t(i)]->read_back(&core[i]->cf, 0, width, height, rgba);
        core[i]->end();
        return ok;
    }
    bool read_back(void*, unsigned index, int width, int height, std::vector<unsigned char>& rgba) override {
        return renderers[0]->read_back(targets[0], index, width, height, rgba);
    }
    void release_back_buffers() override {
        each([&](int, ui::Renderer& r) { r.release_back_buffers(); });
    }
    void set_hdr(float scale, bool srgb) override {
        each([&](int, ui::Renderer& r) { r.set_hdr(scale, srgb); });
    }
    bool draw_model(const char* name, const ui::ModelView& view) override {
        bool drawn[kRenderers + 1] = {};
        each([&](int i, ui::Renderer& r) { drawn[i] = r.draw_model(name, view); });
        for (int i = 1; i < count(); i++) mismatches += drawn[i] != drawn[0];
        return drawn[0];
    }

    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices) override {
        return made([&](Rml::RenderInterface& r) { return r.CompileGeometry(vertices, indices); });
    }
    void RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation, Rml::TextureHandle texture) override {
        each([&](int i, ui::Renderer& r) { r.rml()->RenderGeometry(of(geometry, i), translation, of(texture, i)); });
    }
    void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override {
        let_go(geometry, [](Rml::RenderInterface& r, uintptr_t h) { r.ReleaseGeometry(h); });
    }
    Rml::TextureHandle LoadTexture(Rml::Vector2i& dimensions, const Rml::String& source) override {
        Rml::Vector2i d[kRenderers + 1];
        int i = 0;
        const Rml::TextureHandle t = made([&](Rml::RenderInterface& r) {
            d[i] = dimensions;
            return r.LoadTexture(d[i++], source);
        });
        for (int k = 1; k < count(); k++) mismatches += d[k] != d[0];
        dimensions = d[0];
        return t;
    }
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions) override {
        return made([&](Rml::RenderInterface& r) { return r.GenerateTexture(source, dimensions); });
    }
    void ReleaseTexture(Rml::TextureHandle texture) override {
        let_go(texture, [](Rml::RenderInterface& r, uintptr_t h) { r.ReleaseTexture(h); });
    }
    void EnableScissorRegion(bool enable) override {
        each([&](int, ui::Renderer& r) { r.rml()->EnableScissorRegion(enable); });
    }
    void SetScissorRegion(Rml::Rectanglei region) override {
        each([&](int, ui::Renderer& r) { r.rml()->SetScissorRegion(region); });
    }
    void EnableClipMask(bool enable) override {
        each([&](int, ui::Renderer& r) { r.rml()->EnableClipMask(enable); });
    }
    void RenderToClipMask(Rml::ClipMaskOperation operation, Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation) override {
        each([&](int i, ui::Renderer& r) { r.rml()->RenderToClipMask(operation, of(geometry, i), translation); });
    }
    void SetTransform(const Rml::Matrix4f* transform) override {
        each([&](int, ui::Renderer& r) { r.rml()->SetTransform(transform); });
    }
    // (Layers are numbers that every renderer hands out the same: the base layer is 0.)
    Rml::LayerHandle PushLayer() override {
        Rml::LayerHandle l[kRenderers + 1] = {};
        each([&](int i, ui::Renderer& r) { l[i] = r.rml()->PushLayer(); });
        for (int i = 1; i < count(); i++) mismatches += l[i] != l[0];
        return l[0];
    }
    void CompositeLayers(Rml::LayerHandle source, Rml::LayerHandle destination, Rml::BlendMode blend_mode,
                         Rml::Span<const Rml::CompiledFilterHandle> filters) override {
        each([&](int i, ui::Renderer& r) {
            std::vector<Rml::CompiledFilterHandle> f;
            for (const Rml::CompiledFilterHandle h : filters) f.push_back(of(h, i));
            r.rml()->CompositeLayers(source, destination, blend_mode, {f.data(), f.size()});
        });
    }
    void PopLayer() override {
        each([&](int, ui::Renderer& r) { r.rml()->PopLayer(); });
    }
    Rml::TextureHandle SaveLayerAsTexture() override {
        return made([&](Rml::RenderInterface& r) { return r.SaveLayerAsTexture(); });
    }
    Rml::CompiledFilterHandle SaveLayerAsMaskImage() override {
        return made([&](Rml::RenderInterface& r) { return r.SaveLayerAsMaskImage(); });
    }
    Rml::CompiledFilterHandle CompileFilter(const Rml::String& name, const Rml::Dictionary& parameters) override {
        return made([&](Rml::RenderInterface& r) { return r.CompileFilter(name, parameters); });
    }
    void ReleaseFilter(Rml::CompiledFilterHandle filter) override {
        let_go(filter, [](Rml::RenderInterface& r, uintptr_t h) { r.ReleaseFilter(h); });
    }
    Rml::CompiledShaderHandle CompileShader(const Rml::String& name, const Rml::Dictionary& parameters) override {
        return made([&](Rml::RenderInterface& r) { return r.CompileShader(name, parameters); });
    }
    void RenderShader(Rml::CompiledShaderHandle shader, Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
                      Rml::TextureHandle texture) override {
        each([&](int i, ui::Renderer& r) { r.rml()->RenderShader(of(shader, i), of(geometry, i), translation, of(texture, i)); });
    }
    void ReleaseShader(Rml::CompiledShaderHandle shader) override {
        let_go(shader, [](Rml::RenderInterface& r, uintptr_t h) { r.ReleaseShader(h); });
    }

    int count() const { return int(renderers.size()); }
    // Renderer i's calls, counted as its own (ui_render_compare_hooks.c).
    template <typename F>
    void each(F&& f) {
        for (int i = 0; i < count(); i++) {
            g_urc_who = i < kRenderers ? i : -1;  // (vk-core: no D3D12 calls to count)
            f(i, *renderers[i]);
        }
        g_urc_who = -1;
    }

private:
    static uintptr_t of(uintptr_t handle, int i) { return handle ? reinterpret_cast<const Handles*>(handle)->h[i] : 0; }
    // A handle each renderer makes: none if the first made none (and then the others' are let go of, as a mismatch).
    template <typename F>
    uintptr_t made(F&& make) {
        auto* h = new Handles;
        each([&](int i, ui::Renderer& r) { h->h[i] = uintptr_t(make(*r.rml())); });
        bool any = false, all = true;
        for (int i = 0; i < count(); i++) {
            any = any || h->h[i];
            all = all && h->h[i];
        }
        if (any && !all) mismatches++;
        if (!h->h[0]) {
            delete h;
            return 0;
        }
        return reinterpret_cast<uintptr_t>(h);
    }
    template <typename F>
    void let_go(uintptr_t handle, F&& f) {
        if (!handle) return;
        auto* h = reinterpret_cast<Handles*>(handle);
        each([&](int i, ui::Renderer& r) {
            if (h->h[i]) f(*r.rml(), h->h[i]);
        });
        delete h;
    }
};

// RmlUi's clock: 1/60 s a frame, whatever the GPU takes, so the pages are drawn the same way on every run.
class Clock final : public Rml::SystemInterface {
public:
    double now = 0.0;
    double GetElapsedTime() override { return now; }
    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override {
        if (type <= Rml::Log::LT_WARNING) std::fprintf(stderr, "[rml] %s\n", message.c_str());
        return true;
    }
};

// ---- Pages ----

const char* const kStyle = R"(
body { width: 100%; height: 100%; font-family: Alegreya Sans; font-size: 22px; color: #f0e8d8; }
div { display: block; }
.box { position: absolute; }
)";

const char* const kClipPage = R"(<rml><head><style>
.round { border-radius: 48px; overflow: hidden; background-color: #3a6ea5c0; padding: 18px; }
.inner { border-radius: 28px; overflow: hidden; background-color: #e0a030d0; height: 260px; padding: 12px; }
.deep { border-radius: 60px 10px; overflow: hidden; background-color: #20a060e0; height: 200px; margin: 16px; }
.turn { transform: rotate(14deg); }
.tilt { transform: perspective(600px) rotateY(25deg); }
.shadow { box-shadow: #000c 8px 10px 24px 4px, #ff8000c0 0px 0px 14px 2px inset; background-color: #602040; border-radius: 22px; }
.outline { border: 6px #fff8; border-radius: 30px; }
.big { font-size: 44px; font-family: Cinzel; }
</style></head><body>
<div class="box round" style="left: 40px; top: 40px; width: 420px; height: 420px;">
  <div class="inner turn"><div class="deep"><span class="big">Clip in clip in clip</span> The quick brown fox jumps
  over the lazy dog again and again, past the rounded edges of three boxes inside each other.</div></div>
</div>
<div class="box round tilt" style="left: 520px; top: 60px; width: 300px; height: 300px;">
  <div class="inner">Turned in depth, its rounded corners a clip mask through a perspective transform.</div>
</div>
<div class="box shadow" style="left: 880px; top: 80px; width: 320px; height: 200px;">A box shadow and an inset one.</div>
<div class="box outline" style="left: 880px; top: 340px; width: 320px; height: 140px;">A rounded border</div>
<div class="box round" style="left: 520px; top: 420px; width: 300px; height: 240px; transform: rotate(-7deg) scale(1.1);">
  <div class="inner turn" style="transform: rotate(31deg);">Two turns, nested.</div>
</div>
</body></rml>)";

const char* const kFilterPage = R"(<rml><head><style>
.f { position: absolute; width: 230px; height: 130px; border-radius: 18px; background-color: #c04040; padding: 10px;
     font-size: 26px; }
.blur { filter: blur(5px); }
.blur2 { filter: blur(28px); }
.ds { filter: drop-shadow(#000d 10px 12px 7px); background-color: #4080c0; }
.op { filter: opacity(0.45); background-color: #40c080; }
.cm { filter: brightness(1.4) contrast(0.7) saturate(1.8) hue-rotate(40deg) sepia(0.3) grayscale(0.2) invert(0.1); }
.bd { backdrop-filter: blur(9px); background-color: #ffffff30; }
.mask { mask-image: linear-gradient(90deg, #000f, #0000); background-color: #ffd040; }
.g1 { decorator: linear-gradient(120deg, #ff0040, #4000ff 60%, #00ffc0); }
.g2 { decorator: radial-gradient(circle, #ffffff, #ff8000 40%, #200040); }
.g3 { decorator: conic-gradient(from 30deg, #ff0000, #00ff00, #0000ff, #ff0000); }
.g4 { decorator: repeating-linear-gradient(45deg, #000000 0px, #ffffff 9px, #000000 18px); }
.both { filter: blur(3px) drop-shadow(#ff00ffcc 0px 0px 10px); opacity: 0.8; background-color: #208080; }
img { width: 96px; height: 96px; }
</style></head><body>
<div class="f blur" style="left: 30px; top: 30px;">Blurred a little</div>
<div class="f blur2" style="left: 290px; top: 30px;">Blurred a lot</div>
<div class="f ds" style="left: 550px; top: 30px;">Drop shadow</div>
<div class="f op" style="left: 810px; top: 30px;">Opacity filter</div>
<div class="f cm" style="left: 30px; top: 200px;">Colour matrix</div>
<div class="f bd" style="left: 290px; top: 190px;">Backdrop blur over the boxes</div>
<div class="f mask" style="left: 550px; top: 200px;">Mask image</div>
<div class="f both" style="left: 810px; top: 200px;">Blur and shadow</div>
<div class="f g1" style="left: 30px; top: 370px;">Linear</div>
<div class="f g2" style="left: 290px; top: 370px;">Radial</div>
<div class="f g3" style="left: 550px; top: 370px;">Conic</div>
<div class="f g4" style="left: 810px; top: 370px;">Repeating</div>
<div class="f" style="left: 1060px; top: 30px; width: 160px; height: 460px; background-color: #303030;">
  <img src="compare:image"/><img src="compare:image" style="width: 140px; height: 50px;"/>
  <div style="transform: rotate(20deg);"><img src="compare:image" style="width: 60px; height: 60px;"/></div>
</div>
<div class="f" style="left: 30px; top: 540px; width: 1000px; height: 110px; background-color: #00000080;
     font-family: Cinzel; font-size: 34px;">Demon's Souls, a line of text in the display face, and
  <span style="font-family: Material Symbols Rounded; font-size: 40px;">settings home</span> icons.</div>
</body></rml>)";

const char* const kModelPage = R"(<rml><head><style>
.m { position: absolute; decorator: shader("model:moonlight"); }
</style></head><body>
<div class="m" style="left: 60px; top: 60px; width: 300px; height: 300px;"></div>
<div class="m" style="left: 380px; top: 100px; width: 200px; height: 360px; opacity: 0.6;"></div>
<div class="m" style="left: 620px; top: 80px; width: 260px; height: 260px; transform: rotate(25deg);"></div>
<div style="position: absolute; left: 900px; top: 420px; width: 300px; height: 200px; border-radius: 40px;
     overflow: hidden; background-color: #20304080;"><div class="m" style="position: relative; width: 400px;
     height: 300px;"></div></div>
</body></rml>)";

// What a look's sheet draws with (looks.hpp): the UI's own images (res/img, tools/ui/make_ui_art.py), the grain tiled
// and the value box as a nine-patch with corners in dp; a focus bar that breathes; a page that slides in, as the game's
// menus move (linear, 400 px in 0.17 s).
const char* const kLookPage = R"(<rml><head><style>
@spritesheet ui-art { src: /res/img/valuebox.png; resolution: 2x;
    valuebox: 0px 0px 24px 24px; valuebox-inner: 10px 10px 4px 4px; }
@keyframes breathe { from { opacity: 1; } to { opacity: 0.8; } }
@keyframes slide-in { from { transform: translateX(-400px); opacity: 0; } to { transform: none; opacity: 1; } }
.band { position: absolute; left: 0px; top: 56px; width: 1280px; height: 120px; background-color: #2c2b2b;
    decorator: image(/res/img/grain.png repeat left top); border-top: 1px #45433d; border-bottom: 1px #45433d; }
.page { position: absolute; left: 96px; top: 220px; width: 720px; height: 400px;
    animation: 0.17s linear-in-out slide-in; }
.row { display: block; height: 40px; margin-bottom: 8px; }
.label { display: inline-block; width: 340px; height: 32px; padding: 4px 16px; background-color: #333331;
    decorator: image(/res/img/grain.png repeat left top); color: #c8aa8c; }
.focus .label { background-color: #752a29; animation: 0.5s linear-in-out infinite alternate breathe; }
.value { display: inline-block; width: 300px; height: 32px; margin-left: 16px; padding: 4px 14px; color: #c8aa8c;
    decorator: ninepatch(valuebox, valuebox-inner, 5dp); }
</style></head><body>
<div class="band"/>
<div class="page">
  <div class="row focus"><span class="label">Render resolution</span><span class="value">150% (1920 x 1080)</span></div>
  <div class="row"><span class="label">Anti-aliasing</span><span class="value">SMAA</span></div>
  <div class="row"><span class="label">Frame rate</span><span class="value" style="width: 120px;">60 fps</span></div>
</div>
</body></rml>)";

// A 64x64 TGA (stb_image reads it, as the UI's PNGs): a gradient and a disc, half transparent at the edge.
std::vector<unsigned char> test_image() {
    const int n = 64;
    std::vector<unsigned char> f(18 + size_t(n) * n * 4, 0);
    f[2] = 2;  // uncompressed true colour
    f[12] = uint8_t(n);
    f[14] = uint8_t(n);
    f[16] = 32;
    f[17] = 0x28;  // 8 alpha bits, top-down
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            unsigned char* p = f.data() + 18 + (size_t(y) * n + size_t(x)) * 4;
            const float dx = float(x) - 31.5f, dy = float(y) - 31.5f, r = std::sqrt(dx * dx + dy * dy);
            p[0] = uint8_t(255 - x * 4);           // B
            p[1] = uint8_t(y * 4);                 // G
            p[2] = uint8_t(r < 20.f ? 255 : 60);   // R
            p[3] = uint8_t(r < 28.f ? 255 : r < 32.f ? 128 : 0);
        }
    return f;
}

void write_bmp(const std::filesystem::path& path, const std::vector<unsigned char>& rgba, int w, int h) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    const uint32_t data = uint32_t(w) * uint32_t(h) * 4;
    unsigned char hdr[54] = {'B', 'M'};
    const auto put32 = [&](int at, uint32_t v) { std::memcpy(hdr + at, &v, 4); };
    put32(2, 54 + data);
    put32(10, 54);
    put32(14, 40);
    put32(18, uint32_t(w));
    put32(22, uint32_t(-h));  // top-down
    hdr[26] = 1;
    hdr[28] = 32;
    put32(34, data);
    std::fwrite(hdr, 1, sizeof hdr, f);
    std::vector<unsigned char> bgra(rgba);
    for (size_t i = 0; i + 3 < bgra.size(); i += 4) std::swap(bgra[i], bgra[i + 2]);
    std::fwrite(bgra.data(), 1, bgra.size(), f);
    std::fclose(f);
}

// An FP16 picture as halimg.py reads one (RSX_HDR_SNAP's HDRP: "HDRP <w> <h>", a newline, then the pixels).
void write_hdrp(const std::filesystem::path& path, const std::vector<uint8_t>& half, int w, int h) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    std::fprintf(f, "HDRP %d %d\n", w, h);
    std::fwrite(half.data(), 1, half.size(), f);
    std::fclose(f);
}

#if defined(URC_VULKAN)
// vk-core's back buffer on its Vulkan device, through the GPU layer only: the D3D12 targets' background copied into
// it before each frame, and its picture read back after one. On the test's own recorder slot (2: CoreSide has 0, 1).
struct VkTargets {
    gpu_device* dev = nullptr;
    int w = 0, h = 0;
    bool hdr = false;
    gpu_format format = GPU_FORMAT_UNKNOWN;
    uint32_t pitch = 0;
    gpu_texture background{}, target{};
    gpu_buffer readback{};
    gpu_fence last = 0;

    gpu_cmd* begin() {
        wait();
        return gpu_cmd_begin(dev, 2);
    }
    void submit(gpu_cmd* c) {
        gpu_cmd_end(dev, c);
        gpu_submit_desc how{};
        how.flags = GPU_SUBMIT_SIGNAL;
        last = gpu_submit(dev, &c, 1, &how);
    }
    void wait() const {
        if (last) gpu_fence_wait(dev, last, 10000);
    }
    gpu_footprint footprint() const {
        gpu_footprint fp{};
        fp.format = format;
        fp.width = uint32_t(w);
        fp.height = uint32_t(h);
        fp.depth = 1;
        fp.row_pitch = pitch;
        return fp;
    }
    // bg: the background's pixels, rows packed (Targets::bg).
    bool create(int width, int height, bool half, const std::vector<uint8_t>& bg) {
        w = width;
        h = height;
        hdr = half;
        format = half ? GPU_FORMAT_R16G16B16A16_FLOAT : GPU_FORMAT_R8G8B8A8_UNORM;
        const size_t row = size_t(w) * (half ? 8 : 4);
        pitch = (uint32_t(row) + 255u) & ~255u;
        gpu_texture_desc td{};
        td.width = uint32_t(w);
        td.height = uint32_t(h);
        td.layers = 1;
        td.mips = 1;
        td.format = format;
        td.samples = 1;
        td.use = GPU_USE_COPY_SRC | GPU_USE_COPY_DST;
        td.state = GPU_STATE_COPY_DEST;
        background = gpu_texture_create(dev, &td);
        td.use = GPU_USE_RT | GPU_USE_COPY_SRC | GPU_USE_COPY_DST;
        td.state = GPU_STATE_PRESENT;
        target = gpu_texture_create(dev, &td);
        gpu_buffer_desc bd{};
        bd.size = uint64_t(pitch) * uint64_t(h);
        bd.use = GPU_USE_COPY_DST;
        bd.memory = GPU_MEM_READBACK;
        bd.state = GPU_STATE_COPY_DEST;
        readback = gpu_buffer_create(dev, &bd);
        bd.use = GPU_USE_COPY_SRC;
        bd.memory = GPU_MEM_UPLOAD;
        bd.state = GPU_STATE_GENERIC_READ;
        const gpu_buffer upload = gpu_buffer_create(dev, &bd);
        uint8_t* p = GPU_VALID(upload) ? static_cast<uint8_t*>(gpu_buffer_map(dev, upload, 0, 0)) : nullptr;
        if (!GPU_VALID(background) || !GPU_VALID(target) || !GPU_VALID(readback) || !p || bg.size() < row * size_t(h)) {
            if (GPU_VALID(upload)) gpu_buffer_destroy(dev, upload, 0);
            return false;
        }
        for (int y = 0; y < h; y++) std::memcpy(p + size_t(pitch) * size_t(y), bg.data() + row * size_t(y), row);
        gpu_cmd* c = begin();
        if (!c) {
            gpu_buffer_destroy(dev, upload, 0);
            return false;
        }
        const gpu_footprint fp = footprint();
        gpu_cmd_copy_buf_to_tex(c, background, 0, 0, 0, 0, upload, &fp);
        gpu_cmd_barrier(c, background, GPU_STATE_COPY_DEST, GPU_STATE_COPY_SOURCE);
        submit(c);
        wait();
        gpu_buffer_destroy(dev, upload, 0);
        return true;
    }
    void destroy() {
        if (!dev) return;
        gpu_wait_idle(dev);
        if (GPU_VALID(background)) gpu_texture_destroy(dev, background, 0);
        if (GPU_VALID(target)) gpu_texture_destroy(dev, target, 0);
        if (GPU_VALID(readback)) gpu_buffer_destroy(dev, readback, 0);
        background = target = gpu_texture{};
        readback = gpu_buffer{};
        w = h = 0;
    }
    void fill() {
        gpu_cmd* c = begin();
        if (!c) return;
        gpu_cmd_barrier(c, target, GPU_STATE_PRESENT, GPU_STATE_COPY_DEST);
        gpu_cmd_copy_texture_whole(c, target, background);
        gpu_cmd_barrier(c, target, GPU_STATE_COPY_DEST, GPU_STATE_PRESENT);
        submit(c);
    }
    // The picture as it is now, rows packed: w * h * (4 or 8) bytes.
    bool read(std::vector<uint8_t>& out) {
        gpu_cmd* c = begin();
        if (!c) return false;
        const gpu_footprint fp = footprint();
        const gpu_box box{0, 0, 0, uint32_t(w), uint32_t(h), 1};
        gpu_cmd_barrier(c, target, GPU_STATE_PRESENT, GPU_STATE_COPY_SOURCE);
        gpu_cmd_copy_tex_to_buf(c, readback, &fp, target, 0, &box);
        gpu_cmd_barrier(c, target, GPU_STATE_COPY_SOURCE, GPU_STATE_PRESENT);
        submit(c);
        wait();
        const size_t row = size_t(w) * (hdr ? 8 : 4), bytes = size_t(pitch) * size_t(h);
        const auto* p = static_cast<const uint8_t*>(gpu_buffer_map(dev, readback, 0, bytes));
        if (!p) return false;
        out.resize(row * size_t(h));
        for (int y = 0; y < h; y++) std::memcpy(out.data() + row * size_t(y), p + size_t(pitch) * size_t(y), row);
        gpu_buffer_unmap(dev, readback, 0, 0);
        return true;
    }
};
#endif

struct Page {
    std::string name;
    int w = 1280, h = 720;
    bool hdr = false;
    float hdr_scale = 1.f;
    bool hdr_srgb = false;
    std::function<void()> open;
    std::function<void(Tee&)> draws;  // before end_frame
    bool still = false;                // drawn alike in every frame (the test's own pages: no animation, fixed times)
};

std::vector<Rml::ElementDocument*> gDocuments;  // the pages' own documents, closed after each page

void open_rml(const char* rml) {
    std::string text = rml;
    text.insert(text.find("<style>") + 7, kStyle);
    if (Rml::ElementDocument* d = ui::host::context()->LoadDocumentFromMemory(text, "[ui_render_compare]")) {
        d->Show();
        gDocuments.push_back(d);
    } else {
        std::fprintf(stderr, "ui_render_compare: a page's document did not load\n");
    }
}

// The F1 menu, made once as in the game: it stays when the pages close (it is permanent), hidden.
ui::MenuShell& menu_shell() {
    if (ui::Document* bar = ui::find_document(ui::DocumentScope::MenuBar)) return static_cast<ui::MenuShell&>(*bar);
    return static_cast<ui::MenuShell&>(ui::push_document(std::make_unique<ui::MenuShell>(), false));
}

// Settings on the tab of that title (settings_catalog.hpp's), or as it opens (""): in the F1 menu as its entry opens
// it, or on its own as the start screen opens it (prelaunch).
ui::SettingsPage* open_settings(const std::string& tab, bool prelaunch) {
    ui::MenuShell* shell = nullptr;
    if (prelaunch) {
        shell = &static_cast<ui::MenuShell&>(
            ui::push_document(std::make_unique<ui::MenuShell>(ui::MenuShell::Standalone{})));
    } else {
        shell = &menu_shell();
        shell->show();
        shell->open_settings();
    }
    ui::SettingsPage* page = shell->settings_page();
    if (!page) std::fprintf(stderr, "ui_render_compare: Settings did not open\n");
    else if (!tab.empty() && !page->show_tab(tab)) std::fprintf(stderr, "ui_render_compare: no tab %s\n", tab.c_str());
    return page;
}

// Settings in the F1 menu (or on its own, as the start screen opens it) on that tab with the focus on that row, and a
// key pressed there: Enter (its list, or typing), Preview, Compare held.
void open_settings_row(const std::string& tab, const std::string& row, ui::menu::Command command,
                       bool prelaunch = false) {
    ui::SettingsPage* page = open_settings(tab, prelaunch);
    if (!page || !page->focus_row(row)) {
        std::fprintf(stderr, "ui_render_compare: no row %s\n", row.c_str());
        return;
    }
    page->command(command, true);
}

// Change Buttons as Settings opens it (Controls > Change Buttons): the look's own (Alpha UI's window, a page over
// Settings in a look with looks.hpp's pages), on the keys or the gamepad, the focus on that row (the count of rows:
// Restore) and input, waiting for that row's input, or with Help open.
void open_controls(bool keys, int row, int slot, bool wait, bool help) {
    open_settings_row("Controls", "Change Buttons", ui::menu::Command::Confirm);
    if (auto* page = dynamic_cast<ui::ControlsPage*>(menu_shell().page())) {
        page->show_keys(keys);
        page->focus(row, slot);
        if (wait) page->wait();
        if (help) page->open_help();
    }
}

// Made-up players met over the last 14 days (names and keys made up): help both ways, invasions both ways, an Old
// Monk, one blocked, one reported; more than a page of them.
std::vector<ps3_net_player> standin_players() {
    struct P {
        const char* name;
        const char* key;
        const char* met;
        int host;
        long long ago;
        int blocked, reported;
    };
    const P list[] = {
        {"Gray_Wanderer", "a1b2c3d4e5f60718", "help", 1, 7200, 0, 0},
        {"Ashen_Pilgrim", "0f1e2d3c4b5a6978", "invasion", 1, 30000, 0, 1},
        {"Marsh_Lantern", "1122334455667788", "help", 0, 90000, 0, 0},
        {"Quiet_Tide", "99aabbccddeeff00", "monk", 0, 200000, 0, 0},
        {"Rust_Lark", "5566778899aabbcc", "invasion", 0, 400000, 0, 0},
        {"Pale_Rook", "deadbeef00112233", "", 0, -1, 1, 0},
        {"Ember_Sparrow", "0a1b2c3d4e5f6a7b", "help", 1, 800000, 0, 0},
        {"Old_Hollow", "f0e1d2c3b4a59687", "help", 0, 1000000, 0, 0},
    };
    std::vector<ps3_net_player> out;
    const long long now = static_cast<long long>(std::time(nullptr));
    for (const P& p : list) {
        ps3_net_player n{};
        std::snprintf(n.name, sizeof n.name, "%s", p.name);
        std::memcpy(n.fingerprint, p.key, std::min(sizeof n.fingerprint, std::strlen(p.key)));
        std::snprintf(n.met, sizeof n.met, "%s", p.met);
        n.host = p.host;
        n.at = p.ago < 0 ? -1 : now - p.ago;
        n.blocked = p.blocked;
        n.reported = p.reported;
        n.reportable = !p.reported;
        out.push_back(n);
    }
    return out;
}

// Players as Settings opens it (Network > Players you met): the look's own (Alpha UI's window, a page over Settings in
// a look with looks.hpp's pages), from the made-up list (or offline), the focus on that player.
void open_players(bool offline, int focus) {
    ui::players::set_test_list(standin_players(), 14, offline);
    open_settings_row("Network", "Players you met", ui::menu::Command::Confirm);
    if (auto* page = dynamic_cast<ui::PlayersPage*>(menu_shell().page())) page->focus_player(focus);
}

// The crash window as the crash dialog shows it (1024 x 640), for a made-up crash; its buttons do nothing here.
void open_crash() {
    static const ui::crash_dialog::Content content{
        .what = "access violation writing 0000000000000000",
        .details = "made up for the test",
    };
    static const ui::crash_dialog::Actions actions{};
    ui::crash_dialog::push_window(content, actions, {});
}

// A note over the game (overlay.hpp's toasts) as the overlay shows it, over nothing else: a warning, an outcome (a
// plain note), an info, a trophy, or the menu hint. The words are the port's own kinds of note; the trophy made up.
ui::Document* gNoteOverlay = nullptr;  // the note pages' overlay: passive, so close_all_documents leaves it up

void open_note(const std::string& kind) {
    gNoteOverlay = &ui::push_document(std::make_unique<ui::Overlay>(), true, true);
    if (kind == "hint") {
        ui::show_menu_notification();
        return;
    }
    ui::Toast t{.duration = std::chrono::seconds(60)};
    if (kind == "warning") {
        t.type = "warning";
        t.title = "Mods";
        t.content = "Texture pack 2 holds two versions: keep one, then refresh the list.";
    } else if (kind == "info") {
        t.type = "info";
        t.title = "Seamless co-op";
        t.content = "Copied. Send it to your friends, not in public.";
    } else if (kind == "done") {
        t.title = "Players";
        t.content = "Gray_Wanderer is blocked.";
    } else {
        t.type = "trophy";
        t.title = "<toast-title>Trophy unlocked</toast-title><grade class=\"gold\"><icon class=\"trophy\"/>Gold</grade>";
        t.content = "<trophy-name>Every trophy</trophy-name>";
        t.icon = "<icon class=\"trophy\"/>";
    }
    ui::push_toast(std::move(t));
}

// The on-screen keyboard as the game opens it (cellOskDialog), or Co-op's Public address: a prompt, a made-up address.
void open_osk() {
    ui::push_document(std::make_unique<ui::OskWindow>(ui::OskWindow::Props{
        .prompt = "Your public address, like 203.0.113.7",
        .text = u"203.0.113.7",
        .limit = 15,
    }));
}

// The start screen with a new version found (a made-up 0.9.0).
void open_start_update() {
    static const ui::updates::Release release{.version = "0.9.0", .notes = {"Made up for the test."}};
    ui::updates::set_test_found(&release);
    ui::push_document(std::make_unique<ui::Prelaunch>());
}

// Settings closed on that tab's row and opened again: it opens where it was left.
void reopen_settings(const std::string& tab, const std::string& row) {
    ui::SettingsPage* page = open_settings(tab, false);
    if (!page || !page->focus_row(row)) {
        std::fprintf(stderr, "ui_render_compare: no row %s\n", row.c_str());
        return;
    }
    menu_shell().open_settings();  // (the page closes, and Settings opens again)
}

// The menus in that look (looks.hpp): the ui_look setting, applied as the Menu look row applies it.
void use_look(std::string_view id) {
    if (ui::settings::get("menu_look") == id) return;
    ui::settings::set("menu_look", std::string(id));
    ui::looks::apply();
}

// A stand-in trophy set for the Trophies pages (the test has no disc): made-up trophies, none of the game's, with no
// icons, so each shows its grade's cup. Fixed unlock times; the dates are drawn in the PC's time zone.
bool standin_trophies(sceNpTrophySnapshot& s) {
    struct T {
        unsigned grade;
        bool unlocked;
        const char* name;
        const char* detail;
    };
    static const T kSet[] = {
        {1, false, "Every trophy", "Earn every other trophy."},
        {2, false, "Return to slumber", "See the end of the game."},
        {2, false, "Every demon's soul", "Hold the soul of every demon at once."},
        {2, true, "The Nexus restored", "Clear the first area of every archstone."},
        {3, true, "Pure white", "Raise your character tendency to pure white."},
        {3, false, "Pure black", "Lower your character tendency to pure black."},
        {3, true, "A world in white", "Raise a world's tendency to pure white."},
        {4, true, "First steps", "Leave the Nexus for the first time."},
        {4, true, "Keeper of the flame", "Speak with the Maiden in Black."},
        {4, false, "Smith's apprentice", "Have a weapon reinforced to its limit."},
        {4, true, "A friend in need", "Help another player defeat a demon."},
        {4, false, "Hunter of the dark", "Defeat an invader in your own world."},
        {4, true, "Spell weaver", "Learn every kind of spell once."},
        {4, false, "Collector", "Own every ring."},
    };
    s = sceNpTrophySnapshot{};
    std::snprintf(s.title, sizeof s.title, "%s", "Demon's Souls");
    s.count = static_cast<unsigned>(std::size(kSet));
    for (unsigned i = 0; i < s.count; i++) {
        sceNpTrophySnapshotEntry& e = s.trophies[i];
        e.trophyId = static_cast<int>(i);
        e.grade = kSet[i].grade;
        e.unlocked = kSet[i].unlocked;
        e.unix_time = e.unlocked ? 1794253620ull + i * 86400ull : 0;
        std::snprintf(e.name, sizeof e.name, "%s", kSet[i].name);
        std::snprintf(e.detail, sizeof e.detail, "%s", kSet[i].detail);
        s.per_grade[e.grade]++;
        if (e.unlocked) {
            s.unlocked++;
            s.unlocked_per_grade[e.grade]++;
        }
    }
    s.percent = static_cast<int>(100 * s.unlocked / s.count);
    return true;
}

void open_menu(bool quit);

// Trophies as the F1 menu opens it, from the stand-in set (or no set): the look's own (Alpha UI's window, a page in a
// look with looks.hpp's pages), with the focus on that trophy.
void open_trophies(bool set, int focus) {
    if (set) ui::trophy_set::set_test_source(standin_trophies);
    else ui::trophy_set::set_test_source([](sceNpTrophySnapshot&) { return false; });
    open_menu(false);
    for (size_t i = 0; i < ui::menu::entries().size(); i++)
        if (ui::menu::entries()[i].title == "Trophies") ui::menu::entries()[i].choose(menu_shell());
    if (auto* page = dynamic_cast<ui::TrophiesPage*>(menu_shell().page())) page->focus_trophy(focus);
}

// A stand-in mods folder for the Mods pages (made-up mods of a file or two each, nothing of the game's), made again
// beside the scratch data folder: three look mods on (two with the same file), a gameplay mod off, a download with
// two versions in it, and loose files with no game folder. Or an empty one. DES_MODS_DIR points the screens at it.
void standin_plugins(bool on);
bool g_pluginsApplied = false;   // standin_plugins(true) ran mods::apply: its profile, mods and plugins are this run's

void standin_mods(bool any) {
    if (g_pluginsApplied) standin_plugins(false);
    const std::filesystem::path data = std::getenv("DES_DATA_DIR") ? std::getenv("DES_DATA_DIR") : "";
    const std::filesystem::path dir = data.parent_path() / (any ? "mods-standin" : "mods-empty");
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    const auto put = [&](const char* rel) {
        const std::filesystem::path p = dir / std::filesystem::u8path(rel);
        std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream(p, std::ios::binary) << "stand-in";
    };
    if (any) {
        put("Clearer text/font/menu_font.ccm");
        put("Warmer torchlight/sfx/frpg_sfxbnd_m02.ffxbnd");
        put("Darker nights/sfx/frpg_sfxbnd_m02.ffxbnd");
        put("Darker nights/param/drawparam/m02_drawparam.parambnd");
        put("Harder enemies/param/gameparam/gameparam.parambnd");
        put("Texture pack 2/1080p/menu/menu_tex.tpf");
        put("Texture pack 2/4K/menu/menu_tex.tpf");
        put("Old menu font/oldfont.ccm");
        std::ofstream(dir / "load_order.txt", std::ios::binary)
            << "on Clearer text\non Warmer torchlight\non Darker nights\noff Harder enemies\n";
    }
    _putenv_s("DES_MODS_DIR", dir.string().c_str());
}

// Mods as the F1 menu opens it, from the stand-in folder: the look's own (Alpha UI's window, a page in a look with
// looks.hpp's pages), the focus on the mod of that name, or Good to know open.
void open_mods(bool any, const std::string& focus, bool help) {
    standin_mods(any);
    open_menu(false);
    for (size_t i = 0; i < ui::menu::entries().size(); i++)
        if (ui::menu::entries()[i].title == "Mods") ui::menu::entries()[i].choose(menu_shell());
    if (auto* page = dynamic_cast<ui::ModsPage*>(menu_shell().page())) {
        if (!focus.empty()) page->focus_mod(focus);
        if (help) page->open_help();
    }
}

// The stand-in mods folder with a mod profile (soulbrandt.me3) of two of its mods and three plugins, made-up files:
// one allowed in the scratch data folder's plugins_allowed.txt, so this run loads it (mods::apply runs, as at a start),
// one not allowed yet, and one that isn't there. With `on` false, no plugins again: apply on an empty folder, and
// PS3_VFS_MODS and DES_PLUGINS empty, as before any of this.
void standin_plugins(bool on) {
    const std::filesystem::path data = ui::report::data_dir();
    const std::filesystem::path plugins = data.parent_path() / "plugins-standin";
    std::error_code ec;
    if (!on) {
        g_pluginsApplied = false;
        const std::filesystem::path none = data.parent_path() / "mods-none";
        std::filesystem::create_directories(none, ec);
        _putenv_s("DES_MODS_DIR", none.string().c_str());
        _putenv_s("PS3_VFS_MODS", "");
        _putenv_s("DES_PLUGINS", "");
        ui::mods::apply(data);
        std::filesystem::remove(data / "plugins_allowed.txt", ec);
        return;
    }
    standin_mods(true);
    std::filesystem::create_directories(plugins, ec);
    std::ofstream(plugins / "frame_counter.dll", std::ios::binary) << "stand-in plugin one";
    std::ofstream(plugins / "new_rules.dll", std::ios::binary) << "stand-in plugin two";
    std::ofstream(data / "plugins_allowed.txt", std::ios::binary)
        << ui::sha256_file(plugins / "frame_counter.dll") << " frame_counter.dll\n";
    const char* dir = std::getenv("DES_MODS_DIR");
    const auto native = [&](const char* name) {
        std::string path = (plugins / name).string();
        return "[[natives]]\npath = '" + path + "'\n";
    };
    std::ofstream(std::filesystem::path(dir) / "soulbrandt.me3", std::ios::binary)
        << "profileVersion = \"v1\"\n[[packages]]\npath = 'Clearer text'\n[[packages]]\npath = 'Darker nights'\n"
        << native("frame_counter.dll") << native("new_rules.dll") << native("missing.dll");
    _putenv_s("PS3_VFS_MODS", "");
    _putenv_s("DES_PLUGINS", "");
    ui::mods::apply(data);
    g_pluginsApplied = true;
}

// Mods with the stand-in plugins, as the F1 menu opens it: the focus on the plugin of that file name, and its question
// asked (the warning before allowing it) when `ask`.
void open_mods_plugins(const std::string& focus, bool ask) {
    standin_plugins(true);
    open_menu(false);
    for (size_t i = 0; i < ui::menu::entries().size(); i++)
        if (ui::menu::entries()[i].title == "Mods") ui::menu::entries()[i].choose(menu_shell());
    if (auto* page = dynamic_cast<ui::ModsPage*>(menu_shell().page())) {
        if (!focus.empty()) page->focus_mod(focus);
        if (ask) page->command(ui::menu::Command::Confirm, true);
    }
}

// The memory meter's stand-in numbers on (ui_render_compare_stubs.cpp), and one limit reached, once.
extern "C" bool g_ui_compare_meter;
void meter_standin() {
    g_ui_compare_meter = true;
    static bool added = false;
    if (!added) {
        added = true;
        ui::mods_limits::add_for_tests("512 point lights: the light is not drawn. Most of this area's mod files come "
                                       "from \"Boletaria lit\".", "Boletaria lit");
    }
}

// Co-op as the F1 menu opens it, with co-op as that made-up status: the look's own (Alpha UI's window, a page in a
// look with looks.hpp's pages), the focus on that action.
void open_coop(const des::seamless::Status& s, int focus) {
    des::seamless::set_test_status(s);
    open_menu(false);
    for (size_t i = 0; i < ui::menu::entries().size(); i++)
        if (ui::menu::entries()[i].title == "Seamless co-op") ui::menu::entries()[i].choose(menu_shell());
    if (auto* page = dynamic_cast<ui::CoopPage*>(menu_shell().page())) page->focus_action(focus);
}

// Co-op's settings as Settings on Co-op opens them, with co-op as that made-up status: over the Co-op window, alone in
// the menu's frame (Alpha UI); over the Co-op page (a look with looks.hpp's pages), its Settings pressed.
void open_coop_settings(const des::seamless::Status& s) {
    ui::SettingsPage::forget_place();
    open_coop(s, 0);
    if (auto* page = dynamic_cast<ui::CoopPage*>(menu_shell().page())) {
        page->focus_action(9);  // (the last: Settings)
        page->command(ui::menu::Command::Confirm, true);
    } else {
        ui::push_document(ui::menu::screen_alone("Co-op settings"));
    }
}

// A question as it is asked over its page: Host or Join over Co-op (not in co-op), a player's over Players, Quit over
// the start screen (nothing played there, so no lost-progress line).
void open_ask(const std::string& which) {
    if (which == "host" || which == "join") {
        open_coop({}, which == "host" ? 0 : 1);
        if (which == "host") ui::coop::open_host();
        else ui::coop::open_join();
    } else if (which == "player") {
        open_players(false, 0);
        ui::players::open_actions(standin_players().front());
    } else if (which == "quit") {
        ui::push_document(std::make_unique<ui::Prelaunch>());
        ui::request_quit_confirm(false);
    }
}

// A made-up host: the server that introduces players has its room, its router answered, two of four players in and
// one waiting; the codes are made up. With open false, the router opened nothing: the room code alone, and a friend
// who found the game but couldn't get through.
des::seamless::Status standin_host(bool open = true) {
    des::seamless::Status s;
    s.mode = des::seamless::Mode::Host;
    s.started = true;
    s.room_code = "K7Q2M-9XD0R-TB4HW";
    s.code = "7KQ2-M9XD-0RTB-4HWE";
    s.lan_code = "4H2K-PL7Q-ZZ81-C0DE";
    s.router = open ? "Your router opened port 3658 for co-op." : "Your router didn't answer.";
    s.router_done = true;
    s.router_ok = s.show_direct = open;
    s.intro = open ? "Friends can join with this code: the server tells your games each other's addresses, and they "
                     "connect directly."
                   : "Friends can join with this code: the server tells your games each other's addresses, and they "
                     "connect directly. If a friend can't get through, open port 3658 (TCP and UDP) on your router, or "
                     "let that friend host.";
    if (!open)
        s.stuck = "A friend's game found yours but couldn't get through. Open port 3658 (TCP and UDP) on your router, "
                  "or let that friend host.";
    s.port = 3658;
    s.players = 2;
    s.waiting = 1;
    return s;
}

// A made-up session (docs/169): the host and a friend in 1-1, a friend dead in 1-2 whose ping is slow, and a game that
// waits for a place; you is the host (or, with guest, the first friend). Together for 1 h 12 min.
void standin_session(bool guest) {
    using des::seamless::SessionPlayer;
    std::vector<SessionPlayer> v;
    auto add = [&](const char* name, bool host, bool in, const char* state, uint32_t area, bool soul, int hp, int max,
                   int ping) {
        SessionPlayer p;
        p.name = name;
        p.host = host;
        p.in_session = in;
        p.state = state;
        p.area = area;
        p.soul = soul;
        p.hp = hp;
        p.hp_max = max;
        p.ping_ms = ping;
        p.user = static_cast<uint32_t>(v.size()) + 1;  // (Warp's)
        v.push_back(p);
    };
    add("Ashen_Wanderer", true, true, "Playing", 0x02000000u, false, 742, 742, -1);
    add("NightOfTheMoon", false, true, "Playing", 0x02000000u, true, 380, 455, 46);
    add("Kuromaru", false, true, "Dead, back soon", 0x02010000u, true, 0, 512, 212);
    add("SoftMaiden", false, false, "Waits for a place (the game is full)", 0xFFFFFFFFu, false, 0, 0, -1);
    v[guest ? 1 : 0].you = true;
    des::seamless::set_test_session(v, 72 * 60);
}

// Mods from the stand-in folder (its mods on, none in this run: a restart waits), the focus on Restart now (a page's),
// and with ask its question as in the game; host: as the host of a co-op session.
void open_mods_restart(bool ask, bool host) {
    if (host) des::seamless::set_test_status(standin_host());
    open_mods(true, "", false);
    if (auto* page = dynamic_cast<ui::ModsPage*>(menu_shell().page())) page->focus_restart();
    if (ask) ui::menu::restart_for_mods();
}

// A made-up guest, connected (or its connection lost); or still connecting, its network and the host's in the way.
des::seamless::Status standin_guest(bool lost, bool connecting = false) {
    des::seamless::Status s;
    s.mode = des::seamless::Mode::Join;
    s.started = true;
    s.link = connecting ? des::seamless::Status::Link::Connecting
             : lost     ? des::seamless::Status::Link::Lost
                        : des::seamless::Status::Link::Connected;
    if (connecting) {
        s.join = "The host's game was found, but your two networks block a direct connection. The host can open "
                 "port 3658 (TCP and UDP), one of you can host instead, or one of you can use another network (a "
                 "phone hotspot rarely helps). Your game keeps trying.";
        s.join_warn = true;
    }
    return s;
}

// A setting as its row sets it, for a page that shows it: the prompts' buttons (DES_GLYPHS), the UI scale (ui_scale,
// applied as its row applies it). close_pages puts both back.
void use_setting(const std::string& key, const std::string& value) {
    ui::settings::set(key, value);
    if (key == "ui_scale") ui::apply_scale();
}

void close_pages() {
    ui::close_all_documents();
    if (gNoteOverlay) gNoteOverlay->force_hide(true);  // (a passive document: the next update removes it)
    gNoteOverlay = nullptr;
    if (ui::settings::get("DES_GLYPHS") != "auto") ui::settings::set("DES_GLYPHS", "auto");
    if (ui::settings::get("ui_scale") != "0") use_setting("ui_scale", "0");
    ui::get_toasts().clear();
    ui::updates::set_test_found(nullptr);
    ui::trophy_set::set_test_source({});
    des::seamless::set_test_status({});
    des::seamless::set_test_session({}, 0);
    ui::players::clear_test_list();
    _putenv_s("DES_MODS_DIR", "");
    ui::SettingsPage::forget_place();  // (Settings opens where it was left: each page starts as at the game's start)
    for (Rml::ElementDocument* d : gDocuments) d->Close();
    gDocuments.clear();
}

// The F1 menu as F1 opens it (des_ui.cpp's open_menu_bar), and with its Quit question over it.
void open_menu(bool quit) {
    menu_shell().show();
    if (quit) ui::request_quit_confirm();
}

// The F1 menu with the question its closing asks while two settings wait for a restart, and with mods: a mod change
// as well (the stand-in list as a Mods screen left it, three mods on that this run doesn't have). The question's text
// is made as it is asked, so the settings go back at once, and the scratch settings.ini as it was (or none), for the
// next run.
void open_menu_restart(bool mods) {
    standin_mods(mods);
    ui::ModsState().load();  // (what the F1 menu's closing compares: this page's, whatever ran before it)
    open_menu(false);
    const std::filesystem::path ini = std::filesystem::u8path(ui::settings::path());
    std::ifstream in(ini, std::ios::binary);
    const bool had = in.good();
    const std::string before((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    ui::settings::set("DES_MAXIMIZED", "0");
    ui::settings::set("DES_NET_P2P_PORT", "4000");
    ui::ask(ui::menu::restart_question({}));
    ui::settings::set("DES_MAXIMIZED", "1");
    ui::settings::set("DES_NET_P2P_PORT", "3658");
    std::error_code ec;
    if (had) std::ofstream(ini, std::ios::binary | std::ios::trunc) << before;
    else std::filesystem::remove(ini, ec);
}

// The models, drawn as host.cpp draws the sword cursor and the lizard, at fixed times.
void draw_models(Tee& tee) {
    if (const ui::models::Model* m = ui::models::get("moonlight")) {
        float lo[3], hi[3];
        ui::models::bounds(*m, lo, hi);
        ui::ModelView v;
        std::memcpy(v.rotation, ui::models::look("moonlight", 0.f).rotation, sizeof v.rotation);
        v.pivot[1] = lo[1];
        v.at[0] = 1000.f;
        v.at[1] = 160.f;
        v.scale = hi[1] > lo[1] ? 220.f / (hi[1] - lo[1]) : 0.f;
        if (v.scale > 0.f) tee.draw_model("moonlight", v);
    }
    ui::ModelView v;
    v.time = 1.37;
    std::memcpy(v.rotation, ui::models::look("lizard", 40.f).rotation, sizeof v.rotation);
    v.turning = ui::models::spin("lizard") != 0.f;
    v.at[0] = 60.f;
    v.at[1] = 380.f;
    v.size[0] = v.size[1] = 300.f;
    tee.draw_model("lizard", v);
    ui::ModelView w;
    std::memcpy(w.rotation, ui::models::look("moonlight", 30.f).rotation, sizeof w.rotation);
    w.at[0] = 640.f;
    w.at[1] = 400.f;
    w.size[0] = 240.f;
    w.size[1] = 280.f;
    tee.draw_model("moonlight", w);
}

// --rml: every element of the context's documents as a line of text, indented by depth: its tag, its attributes in
// name order, the pseudo-classes set on it, its border box, and the text of text elements. Two builds' dumps of a page
// compared show whether a change moved anything in the DOM or the layout, where the pictures show only what is drawn.
void dump_element(std::string& out, Rml::Element* e, int depth) {
    out.append(size_t(depth) * 2, ' ');
    if (auto* t = rmlui_dynamic_cast<Rml::ElementText*>(e)) {
        out += '"';
        for (char c : t->GetText()) out += c == '\n' ? std::string("\\n") : std::string(1, c);
        out += "\"\n";
        return;
    }
    out += '<' + e->GetTagName();
    std::vector<std::pair<std::string, std::string>> attributes;
    for (const auto& [name, value] : e->GetAttributes()) attributes.emplace_back(name, value.Get<Rml::String>());
    std::sort(attributes.begin(), attributes.end());
    for (const auto& [name, value] : attributes) out += ' ' + name + "=\"" + value + '"';
    out += '>';
    Rml::StringList pseudo = e->GetActivePseudoClasses();
    std::sort(pseudo.begin(), pseudo.end());
    for (const Rml::String& p : pseudo) out += " :" + p;
    const Rml::Vector2f at = e->GetAbsoluteOffset(Rml::BoxArea::Border), size = e->GetBox().GetSize(Rml::BoxArea::Border);
    char box[96];
    std::snprintf(box, sizeof box, " @%.2f,%.2f %.2fx%.2f%s\n", at.x, at.y, size.x, size.y, e->IsVisible() ? "" : " hidden");
    out += box;
    for (int i = 0; i < e->GetNumChildren(); i++) dump_element(out, e->GetChild(i), depth + 1);
}

void dump_documents(std::string& out) {
    Rml::Context* c = ui::host::context();
    for (int i = 0; i < c->GetNumDocuments(); i++) {
        Rml::ElementDocument* d = c->GetDocument(i);
        out += "document " + d->GetSourceURL() + '\n';
        dump_element(out, d, 1);
    }
}

// The page as it is, then each row of its first pane focused in turn, as the arrows focus them, and the documents
// again: what a row shows beside it (its help, its choices) is built only when it has the focus.
bool write_rml(const std::filesystem::path& path) {
    std::string out;
    dump_documents(out);
    Rml::Context* c = ui::host::context();
    Rml::ElementList panes;
    for (int i = c->GetNumDocuments() - 1; i >= 0 && panes.empty(); i--) c->GetDocument(i)->GetElementsByTagName(panes, "pane");
    if (!panes.empty()) {
        Rml::Element* rows = panes.front();
        for (int i = 0; i < rows->GetNumChildren(); i++) {
            Rml::Element* row = rows->GetChild(i);
            if (row->GetTagName() == "section-heading" || !row->Focus(true)) continue;
            ui::update();
            c->Update();
            out += "\nrow " + std::to_string(i) + '\n';
            dump_documents(out);
        }
    }
    FILE* f = std::fopen(path.string().c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
    return std::fclose(f) == 0 && ok;
}

std::filesystem::path env_path(const char* name) {
    const char* v = std::getenv(name);
    return v && *v ? std::filesystem::path(v) : std::filesystem::path();
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // (lines kept should the run end abruptly)
    bool warp = false, verbose = false, vk_on = true;
    int frames = 24, probe_x = -1, probe_y = -1;
    std::filesystem::path bmp, rml, scratch, vk_dir;
    std::string only;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--warp") warp = true;
        else if (a == "--verbose") verbose = true;
        else if (a == "--frames" && i + 1 < argc) frames = std::max(2, std::atoi(argv[++i]));
        else if (a == "--bmp" && i + 1 < argc) bmp = argv[++i];
        else if (a == "--rml" && i + 1 < argc) rml = argv[++i];
        else if (a == "--scratch" && i + 1 < argc) scratch = argv[++i];
        else if (a == "--page" && i + 1 < argc) only = argv[++i];
        else if (a == "--vk" && i + 1 < argc) vk_dir = argv[++i];
        else if (a == "--no-vk") vk_on = false;
        else if (a == "--probe" && i + 2 < argc) {
            probe_x = std::atoi(argv[++i]);
            probe_y = std::atoi(argv[++i]);
        }
        else {
            std::fprintf(stderr, "usage: ui_render_compare [--warp] [--frames N] [--bmp DIR] [--rml DIR] [--scratch DIR] [--page NAME] "
                                 "[--probe X Y] [--verbose] [--vk DIR | --no-vk]\n");
            return 2;
        }
    }
    // The UI's settings and data in a folder of the test's own; no input of the user's.
    if (scratch.empty()) scratch = std::filesystem::temp_directory_path() / "ui_render_compare";
    std::error_code ec;
    std::filesystem::create_directories(scratch / "data", ec);
    std::filesystem::create_directories(scratch / "setup", ec);
    if (!bmp.empty()) std::filesystem::create_directories(bmp, ec);
    if (!rml.empty()) std::filesystem::create_directories(rml, ec);
    if (!vk_dir.empty()) {
        std::filesystem::create_directories(vk_dir / "d3d12", ec);
        std::filesystem::create_directories(vk_dir / "vk", ec);
    }
    _putenv_s("DES_DATA_DIR", (scratch / "data").string().c_str());
    // (and to report.hpp's data folder, which may have been looked up before main: the player's own then)
    ui::report::set_data_dir(scratch / "data");
    _putenv_s("DES_SETTINGS", (scratch / "settings.ini").string().c_str());
    _putenv_s("DES_SETUP_DATA", (scratch / "setup").string().c_str());
    _putenv_s("PS3_NO_USER_INPUT", "1");
    _putenv_s("DES_UI_NO_ANIM", "1");
    // The settings as the game reads them at its start (des_ui_early_init): the test's settings.ini, with the options
    // set in the environment pinned, so a run can draw the pages as a player with those settings sees them.
    ui::settings::load_and_apply_env();
    const bool models = !env_path("PS3_VFS_ROOT").empty();

    Device d;
    std::string adapter;
    if (!d.create(warp, adapter)) {
        std::fprintf(stderr, "ui_render_compare: no D3D12 device%s\n", warp ? " (WARP)" : "");
        return 2;
    }
    std::printf("adapter: %s\n", adapter.c_str());
    if (urc_hooks_install(d.list) != 0) {
        std::fprintf(stderr, "ui_render_compare: the command list's calls could not be counted\n");
        return 2;
    }

    // The third and fourth renderers' device: the layer's own over the same D3D12 objects, its back buffers named as
    // textures. Slots 0-2 gpu-dev's, 3-4 the core's side of gpu-core.
    gpu_device_desc gd{};
    gd.cmd_slots = 5;
    gpu_device* gdev = gpu_d3d12_create_on(d.dev, d.queue, &gd);
    if (!gdev) {
        std::fprintf(stderr, "ui_render_compare: no device of the GPU layer\n");
        return 2;
    }
    std::map<void*, std::pair<gpu_texture, gpu_texture_desc>> named;
    const auto back_buffers = [&](void* res, unsigned) -> ui::gpu::BackBuffer {
        auto it = named.find(res);
        if (it == named.end()) {
            gpu_texture_desc td{};
            const gpu_texture t = gpu_d3d12_texture_on(gdev, res, &td);
            if (!t.id) return {};
            it = named.emplace(res, std::make_pair(t, td)).first;
        }
        const gpu_texture_desc& td = it->second.second;
        return {it->second.first.id, int(td.width), int(td.height), td.format};
    };
    CoreSide core_d3d12;
    core_d3d12.dev = gdev;
    core_d3d12.slot0 = 3;
    core_d3d12.whole = true;  // (gpu-core as the game drives it; vk-core from begin_frame, the deferred uploads)

    // vk-core's: a Vulkan device of the layer's (the GPU's), slots 0-1 the core's side, 2 the test's own.
    gpu_device* vdev = nullptr;
    CoreSide core_vk;
#if defined(URC_VULKAN)
    VkTargets vkt;
    if (vk_on) {
        gpu_device_desc vd{};
        vd.cmd_slots = 3;
        vdev = gpu_vk_create(&vd);
        if (vdev) {
            gpu_adapter_info ai{};
            gpu_adapter(vdev, &ai);
            std::printf("vulkan: %s (driver %s)\n", ai.name, ai.driver);
            // The spv target's post-passes without the float controls, which not every device has (rsxc_vk.c picks
            // them by the device for the game's shaders; the menu's need none).
            gpu_sc_spv_set_options(GPU_SC_SPV_DEFAULT & ~(GPU_SC_SPV_FLOAT_PRESERVE | GPU_SC_SPV_DENORM_PRESERVE));
        } else {
            std::printf("vulkan: no device, so no vk-core\n");
        }
    }
    vkt.dev = vdev;
    core_vk.dev = vdev;
#else
    if (!vk_dir.empty()) std::printf("vulkan: this build's runtime has no Vulkan backend, so no vk-core\n");
#endif

    Tee* tee = nullptr;
    const bool started = ui::host::init(
        [&](ui::ImageSource images) -> std::unique_ptr<ui::Renderer> {
            auto t = std::make_unique<Tee>();
            g_urc_who = 0;
            t->renderers.push_back(ui::d3d12::create(d.dev, d.queue, images));
            g_urc_who = 1;
            t->renderers.push_back(ui::gpu::create_d3d12(d.dev, d.queue, images));
            g_urc_who = 2;
            t->renderers.push_back(ui::gpu::create(gdev, 0, back_buffers, images));
            g_urc_who = kCore;
            t->renderers.push_back(ui::gpu::create_core(gdev, images));
            t->core[kCore] = &core_d3d12;
            g_urc_who = kControl;
            t->renderers.push_back(ui::d3d12::create(d.dev, d.queue, images));
            g_urc_who = -1;
            if (vdev) {
                t->renderers.push_back(ui::gpu::create_core(vdev, images));
                t->core[kVk] = &core_vk;
            }
            for (int i = 0; i < t->count(); i++)
                if (!t->renderers[size_t(i)]) {
                    std::fprintf(stderr, "ui_render_compare: the %s renderer did not start\n", kRendererName[i]);
                    return nullptr;
                }
            tee = t.get();
            return t;
        },
        nullptr, 1280, 720);
    if (!started || !tee || !ui::initialize()) {
        std::fprintf(stderr, "ui_render_compare: the UI did not start\n");
        return 2;
    }
    static Clock clock;
    Rml::SetSystemInterface(&clock);
    const std::vector<unsigned char> image = test_image();
    ui::host::add_png("compare:image", image.data(), image.size());

    std::vector<Page> pages;
    // A page for each of Settings' tabs: settings-display, settings-game...
    for (const ui::catalog::TabDesc& t : ui::catalog::tabs()) {
        std::string name = "settings-";
        for (const char c : t.title)
            name += c == ' ' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        pages.push_back({name, 1280, 720, false, 1.f, false, [title = t.title] { open_settings(title, false); }, {}});
    }
    pages.push_back({"settings-prelaunch", 1280, 720, false, 1.f, false, [] { open_settings("", true); }, {}});
    // The start screen over the game, its first choice with the focus.
    pages.push_back({"start", 1280, 720, false, 1.f, false, [] { ui::push_document(std::make_unique<ui::Prelaunch>()); }, {}});
    using ui::menu::Command;
    pages.push_back({"settings-list", 1280, 720, false, 1.f, false,
                     [] { open_settings_row("Display", "Aspect ratio", Command::Confirm); }, {}});
    // A list on a tab long enough to scroll: the rows' scroll box clips, so the list must stay whole.
    pages.push_back({"settings-list-scrolls", 1280, 720, false, 1.f, false,
                     [] { open_settings_row("Network", "Your glow colour", Command::Confirm); }, {}});
    pages.push_back({"settings-preview", 1280, 720, false, 1.f, false,
                     [] { open_settings_row("Picture", "Render resolution", Command::Preview); }, {}});
    pages.push_back({"settings-preview-start", 1280, 720, false, 1.f, false,
                     [] { open_settings_row("Picture", "Render resolution", Command::Preview, true); }, {}});
    pages.push_back({"settings-reopen", 1280, 720, false, 1.f, false,
                     [] { reopen_settings("Picture", "Depth of field"); }, {}});
    pages.push_back({"settings-compare", 1280, 720, false, 1.f, false,
                     [] { open_settings_row("Picture", "Render resolution", Command::Compare); }, {}});
    pages.push_back({"settings-tall", 1920, 1200, false, 1.f, false, [] { open_settings("Network", false); }, {}});
    pages.push_back({"settings-typing", 1280, 720, false, 1.f, false,
                     [] { open_settings_row("Network", "Online name", Command::Confirm); }, {}});
    pages.push_back({"setup-start", 1280, 720, false, 1.f, false, [] {
        ui::push_document(std::make_unique<ui::SetupStartWindow>(ui::SetupStartWindow::Props{}));
    }, {}});
    pages.push_back({"setup-source", 1280, 720, false, 1.f, false, [] {
        ui::push_document(std::make_unique<ui::SetupSourceWindow>(ui::SetupSourceWindow::Props{{}, [](ui::setup::Request) {}}));
    }, {}});
    pages.push_back({"setup-files", 1280, 720, false, 1.f, false, [] {
        ui::SetupFilesWindow::Props p;
        p.onStart = [](ui::setup::Request) {};
        ui::push_document(std::make_unique<ui::SetupFilesWindow>(std::move(p)));
    }, {}});
    pages.push_back({"setup-help", 1280, 720, false, 1.f, false, [] {
        ui::push_document(std::make_unique<ui::SetupHelpWindow>(ui::SetupHelpWindow::Props{[] {}, [] {}}));
    }, {}});
    pages.push_back({"setup-before", 1280, 720, false, 1.f, false, [] {
        ui::SetupBeforeWindow::Props p;
        p.onStart = [](ui::setup::Request) {};
        ui::push_document(std::make_unique<ui::SetupBeforeWindow>(std::move(p)));
    }, {}});
    pages.push_back({"menu", 1280, 720, false, 1.f, false, [] { open_menu(false); }, {}});
    pages.push_back({"menu-quit", 1280, 720, false, 1.f, false, [] { open_menu(true); }, {}});
    pages.push_back({"menu-restart", 1280, 720, false, 1.f, false, [] { open_menu_restart(false); }, {}});
    // Trophies and Mods, as Alpha UI shows them (their windows).
    pages.push_back({"trophies", 1280, 720, false, 1.f, false, [] { open_trophies(true, 1); }, {}});
    pages.push_back({"mods", 1280, 720, false, 1.f, false, [] { open_mods(true, "", false); }, {}});
    pages.push_back({"mods-restart", 1280, 720, false, 1.f, false, [] { open_mods_restart(true, false); }, {}});
    // Change Buttons as Alpha UI shows it (its window).
    pages.push_back({"controls", 1280, 720, false, 1.f, false, [] { open_controls(false, 0, 0, false, false); }, {}});
    // Notes over the game: a warning, a trophy, and the menu hint.
    for (const char* kind : {"warning", "trophy", "hint"})
        pages.push_back({std::string("note-") + kind, 1280, 720, false, 1.f, false, [kind] { open_note(kind); }, {}});
    // The start screen with a new version found: its note and the Update choice stand out.
    pages.push_back({"start-update", 1280, 720, false, 1.f, false, open_start_update, {}});
    // The on-screen keyboard.
    pages.push_back({"osk", 1280, 720, false, 1.f, false, open_osk, {}});
    // The crash window, at its own size.
    pages.push_back({"crash", 1024, 640, false, 1.f, false, open_crash, {}});
    // Players as Alpha UI shows it (its window), from the made-up list.
    pages.push_back({"players", 1280, 720, false, 1.f, false, [] { open_players(false, 0); }, {}});
    // Co-op as Alpha UI shows it (its window): not in co-op, hosting (with the port open, and the room code alone),
    // and joining while the two networks block a direct connection.
    pages.push_back({"coop", 1280, 720, false, 1.f, false, [] { open_coop({}, 0); }, {}});
    pages.push_back({"coop-host", 1280, 720, false, 1.f, false, [] { open_coop(standin_host(), 0); }, {}});
    pages.push_back({"coop-room", 1280, 720, false, 1.f, false, [] { open_coop(standin_host(false), 0); }, {}});
    pages.push_back({"coop-joining", 1280, 720, false, 1.f, false,
                     [] { open_coop(standin_guest(false, true), 0); }, {}});
    // Who is in the session (docs/169), hosting and joined.
    pages.push_back({"coop-session", 1280, 720, false, 1.f, false, [] {
        standin_session(false);
        open_coop(standin_host(), 0);
    }, {}});
    pages.push_back({"coop-session-join", 1280, 720, false, 1.f, false, [] {
        standin_session(true);
        open_coop(standin_guest(false), 0);
    }, {}});
    // The warning before Host or Join while mods are on (four made-up mods: two named, +2 more), over Co-op.
    pages.push_back({"coop-mods", 1280, 720, false, 1.f, false, [] {
        open_coop({}, 0);
        ui::coop::open_mods_warning({"Texture Pack", "Rebalance", "Brighter Torches", "Quiet Menus"}, nullptr);
    }, {}});
    // Co-op's settings alone, over the host's Co-op window (its Settings).
    pages.push_back({"coop-settings", 1280, 720, false, 1.f, false, [] { open_coop_settings(standin_host()); }, {}});
    // A question with named answers: Public address, over the host's Co-op.
    pages.push_back({"coop-address", 1280, 720, false, 1.f, false, [] {
        open_coop(standin_host(), 2);
        ui::coop::open_public_address();
    }, {}});
    // Settings worth comparing between the looks, on Settings' Display tab: the prompts as Xbox buttons and as keys,
    // UI scale 150% on a 1920 x 1080 window, a 2560 x 1440 window at the display's scale, and a 21:9 window.
    const auto with = [](const char* key, const char* value) {
        return [key, value] {
            use_setting(key, value);
            open_settings("Display", false);
        };
    };
    pages.push_back({"glyphs-xbox", 1280, 720, false, 1.f, false, with("DES_GLYPHS", "xbox"), {}});
    pages.push_back({"glyphs-keys", 1280, 720, false, 1.f, false, with("DES_GLYPHS", "keyboard"), {}});
    pages.push_back({"scale-150", 1920, 1080, false, 1.f, false, with("ui_scale", "150"), {}});
    // Small windows: 1024 x 768 at the display's scale, and 900 x 650 at UI scale 125% with a value's list open. The
    // menu must fit the window whole.
    const auto small_list = [] {
        use_setting("ui_scale", "125");
        open_settings_row("Display", "Display mode", Command::Confirm);
    };
    pages.push_back({"small-1024", 1024, 768, false, 1.f, false, [] { open_settings("Display", false); }, {}});
    pages.push_back({"small-list-125", 900, 650, false, 1.f, false, small_list, {}});
    pages.push_back({"window-1440", 2560, 1440, false, 1.f, false, [] { open_settings("Display", false); }, {}});
    pages.push_back({"settings-wide", 2560, 1080, false, 1.f, false, [] { open_settings("Display", false); }, {}});
    // Questions over their pages, in their short words: Host, Join, a player's, the start screen's Quit.
    for (const char* which : {"host", "join", "player", "quit"})
        pages.push_back({std::string("ask-") + which, 1280, 720, false, 1.f, false, [which] { open_ask(which); }, {}});
    // The question before a first report, its tick not yet ticked (the scratch data folder has no answer kept).
    pages.push_back({"report-ack", 1280, 720, false, 1.f, false, [] {
        open_menu(false);
        ui::with_zip_ack(nullptr);
    }, {}});
    // DeS UI's pages, in a build that offers it (looks.hpp). Every page opens in Alpha UI; these switch to DeS UI
    // first.
    use_look("des");
    const bool band = ui::looks::current().id == "des";
    use_look("alpha");
    if (band) {
        const auto in_band = [](std::function<void()> open) {
            return [open = std::move(open)] {
                use_look("des");
                open();
            };
        };
        pages.push_back({"des-menu", 1280, 720, false, 1.f, false, in_band([] { open_menu(false); }), {}});
        pages.push_back({"des-quit", 1280, 720, false, 1.f, false, in_band([] { open_menu(true); }), {}});
        pages.push_back({"des-menu-restart", 1280, 720, false, 1.f, false,
                         in_band([] { open_menu_restart(false); }), {}});
        pages.push_back({"des-menu-restart-mods", 1280, 720, false, 1.f, false,
                         in_band([] { open_menu_restart(true); }), {}});
        // Trophies as a page: the top of the list, further down (the list scrolled, its marks above and below), with
        // no set found, and on its own as the start screen opens it.
        pages.push_back({"des-trophies", 1280, 720, false, 1.f, false, in_band([] { open_trophies(true, 1); }), {}});
        pages.push_back({"des-trophies-down", 1280, 720, false, 1.f, false, in_band([] { open_trophies(true, 9); }), {}});
        pages.push_back({"des-trophies-none", 1280, 720, false, 1.f, false, in_band([] { open_trophies(false, 0); }), {}});
        // Two of them hidden (DES_TROPHY_HIDDEN, the test knob), the focus on one still locked: "Hidden trophy".
        pages.push_back({"des-trophies-hidden", 1280, 720, false, 1.f, false, in_band([] {
            _putenv_s("DES_TROPHY_HIDDEN", "1,4");
            open_trophies(true, 1);
            _putenv_s("DES_TROPHY_HIDDEN", "");
        }), {}});
        // Mods as a page: a mod some of whose files another gives (its arrows to move it), a folder that needs
        // attention, Good to know, and no mods yet.
        pages.push_back({"des-mods", 1280, 720, false, 1.f, false, in_band([] { open_mods(true, "Darker nights", false); }), {}});
        pages.push_back({"des-mods-attention", 1280, 720, false, 1.f, false,
                         in_band([] { open_mods(true, "Texture pack 2", false); }), {}});
        pages.push_back({"des-mods-help", 1280, 720, false, 1.f, false, in_band([] { open_mods(true, "", true); }), {}});
        pages.push_back({"des-mods-empty", 1280, 720, false, 1.f, false, in_band([] { open_mods(false, "", false); }), {}});
        // Restart now with the focus, its question, and the question as the host of a co-op session.
        pages.push_back({"des-mods-restart", 1280, 720, false, 1.f, false,
                         in_band([] { open_mods_restart(false, false); }), {}});
        pages.push_back({"des-mods-restart-ask", 1280, 720, false, 1.f, false,
                         in_band([] { open_mods_restart(true, false); }), {}});
        pages.push_back({"des-mods-restart-host", 1280, 720, false, 1.f, false,
                         in_band([] { open_mods_restart(true, true); }), {}});
        // The fullest prompts (Restart now's among them) in the keys' words, on their own as the start screen opens
        // them (Close in place of Back), and an Xbox pad's: they fit the band.
        pages.push_back({"des-mods-keys", 1280, 720, false, 1.f, false, in_band([] {
            use_setting("DES_GLYPHS", "keyboard");
            standin_mods(true);
            ui::push_document(ui::menu::screen_alone("Mods"));
        }), {}});
        pages.push_back({"des-mods-xbox", 1280, 720, false, 1.f, false, in_band([] {
            use_setting("DES_GLYPHS", "xbox");
            open_mods(true, "Darker nights", false);
        }), {}});
        // Change Buttons as a page over Settings: the gamepad, the keys (the second box of Attack chosen), the keys
        // waiting for Lock on's first input, Help, and Restore at the end of the gamepad's rows.
        pages.push_back({"des-controls", 1280, 720, false, 1.f, false,
                         in_band([] { open_controls(false, 0, 0, false, false); }), {}});
        pages.push_back({"des-controls-keys", 1280, 720, false, 1.f, false,
                         in_band([] { open_controls(true, 7, 1, false, false); }), {}});
        pages.push_back({"des-controls-wait", 1280, 720, false, 1.f, false,
                         in_band([] { open_controls(true, 12, 0, true, false); }), {}});
        pages.push_back({"des-controls-help", 1280, 720, false, 1.f, false,
                         in_band([] { open_controls(true, 0, 0, false, true); }), {}});
        pages.push_back({"des-controls-restore", 1280, 720, false, 1.f, false,
                         in_band([] { open_controls(false, 17, 0, false, false); }), {}});   // (16 buttons, Kick)
        // Notes over the game as stone bars, each kind's mark in its colour; the menu hint low in the middle.
        for (const char* kind : {"warning", "done", "info", "trophy", "hint"})
            pages.push_back({std::string("des-note-") + kind, 1280, 720, false, 1.f, false,
                             in_band([kind] { open_note(kind); }), {}});
        pages.push_back({"des-start-update", 1280, 720, false, 1.f, false, in_band(open_start_update), {}});
        // The on-screen keyboard: the question box with small stone keys, every key and button of Alpha UI's.
        pages.push_back({"des-osk", 1280, 720, false, 1.f, false, in_band(open_osk), {}});
        // The crash window, its red mark kept, the focus on Report on GitHub.
        pages.push_back({"des-crash", 1024, 640, false, 1.f, false, in_band(open_crash), {}});
        // Players as a page over Settings: the list's first page, further down (its marks above and below), and offline
        // (the strip's line, no box).
        pages.push_back({"des-players", 1280, 720, false, 1.f, false, in_band([] { open_players(false, 0); }), {}});
        pages.push_back({"des-players-down", 1280, 720, false, 1.f, false, in_band([] { open_players(false, 6); }), {}});
        pages.push_back({"des-players-offline", 1280, 720, false, 1.f, false, in_band([] { open_players(true, 0); }), {}});
        // Co-op as a page: not in co-op, hosting (the focus on New code; with the port open, and the room code alone),
        // joining while the two networks block a direct connection (in the box), joined (its line in the strip, no
        // box) and a guest whose connection was lost.
        pages.push_back({"des-coop", 1280, 720, false, 1.f, false, in_band([] { open_coop({}, 0); }), {}});
        pages.push_back({"des-coop-host", 1280, 720, false, 1.f, false, in_band([] { open_coop(standin_host(), 1); }), {}});
        pages.push_back({"des-coop-room", 1280, 720, false, 1.f, false,
                         in_band([] { open_coop(standin_host(false), 1); }), {}});
        pages.push_back({"des-coop-joining", 1280, 720, false, 1.f, false,
                         in_band([] { open_coop(standin_guest(false, true), 0); }), {}});
        pages.push_back({"des-coop-mods", 1280, 720, false, 1.f, false, in_band([] {
            open_coop({}, 0);
            ui::coop::open_mods_warning({"Texture Pack", "Rebalance", "Brighter Torches", "Quiet Menus"}, nullptr);
        }), {}});
        pages.push_back({"des-coop-join", 1280, 720, false, 1.f, false,
                         in_band([] { open_coop(standin_guest(false), 0); }), {}});
        pages.push_back({"des-coop-lost", 1280, 720, false, 1.f, false,
                         in_band([] { open_coop(standin_guest(true), 0); }), {}});
        // Who is in the session (docs/169): the host's box (the port open: its longest), and a joined friend's.
        pages.push_back({"des-coop-session", 1280, 720, false, 1.f, false, in_band([] {
            standin_session(false);
            open_coop(standin_host(), 1);
        }), {}});
        pages.push_back({"des-coop-session-room", 1280, 720, false, 1.f, false, in_band([] {
            standin_session(false);
            open_coop(standin_host(false), 1);
        }), {}});
        pages.push_back({"des-coop-session-join", 1280, 720, false, 1.f, false, in_band([] {
            standin_session(true);
            open_coop(standin_guest(false), 0);
        }), {}});
        // Settings on the host's page, with the focus, and the co-op settings it opens over the page.
        pages.push_back({"des-coop-host-settings", 1280, 720, false, 1.f, false,
                         in_band([] { open_coop(standin_host(), 9); }), {}});
        pages.push_back({"des-coop-settings", 1280, 720, false, 1.f, false,
                         in_band([] { open_coop_settings(standin_host()); }), {}});
        // A question with named answers, as rows, Cancel under them: Public address, over the host's page.
        pages.push_back({"des-coop-address", 1280, 720, false, 1.f, false, in_band([] {
            open_coop(standin_host(), 2);
            ui::coop::open_public_address();
        }), {}});
        for (const char* which : {"host", "join", "player", "quit"})
            pages.push_back({std::string("des-ask-") + which, 1280, 720, false, 1.f, false,
                             in_band([which] { open_ask(which); }), {}});
        // Setup keeps its own style in every look: with --bmp, these pictures are the setup-* pages', byte for byte.
        pages.push_back({"des-setup-start", 1280, 720, false, 1.f, false, in_band([] {
            ui::push_document(std::make_unique<ui::SetupStartWindow>(ui::SetupStartWindow::Props{}));
        }), {}});
        pages.push_back({"des-setup-source", 1280, 720, false, 1.f, false, in_band([] {
            ui::push_document(
                std::make_unique<ui::SetupSourceWindow>(ui::SetupSourceWindow::Props{{}, [](ui::setup::Request) {}}));
        }), {}});
        pages.push_back({"des-setup-files", 1280, 720, false, 1.f, false, in_band([] {
            ui::SetupFilesWindow::Props p;
            p.onStart = [](ui::setup::Request) {};
            ui::push_document(std::make_unique<ui::SetupFilesWindow>(std::move(p)));
        }), {}});
        pages.push_back({"des-setup-help", 1280, 720, false, 1.f, false, in_band([] {
            ui::push_document(std::make_unique<ui::SetupHelpWindow>(ui::SetupHelpWindow::Props{[] {}, [] {}}));
        }), {}});
        pages.push_back({"des-setup-before", 1280, 720, false, 1.f, false, in_band([] {
            ui::SetupBeforeWindow::Props p;
            p.onStart = [](ui::setup::Request) {};
            ui::push_document(std::make_unique<ui::SetupBeforeWindow>(std::move(p)));
        }), {}});
        // The settings worth comparing (Alpha UI's above): Xbox buttons, keys, UI scale 150%, a 2560 x 1440 window.
        pages.push_back({"des-glyphs-xbox", 1280, 720, false, 1.f, false, in_band(with("DES_GLYPHS", "xbox")), {}});
        pages.push_back({"des-glyphs-keys", 1280, 720, false, 1.f, false, in_band(with("DES_GLYPHS", "keyboard")), {}});
        pages.push_back({"des-scale-150", 1920, 1080, false, 1.f, false, in_band(with("ui_scale", "150")), {}});
        pages.push_back({"des-small-1024", 1024, 768, false, 1.f, false,
                         in_band([] { open_settings("Display", false); }), {}});
        pages.push_back({"des-small-list-125", 900, 650, false, 1.f, false, in_band(small_list), {}});
        pages.push_back({"des-window-1440", 2560, 1440, false, 1.f, false,
                         in_band([] { open_settings("Display", false); }), {}});
        pages.push_back({"des-trophies-start", 1280, 720, false, 1.f, false, in_band([] {
            ui::trophy_set::set_test_source(standin_trophies);
            ui::push_document(ui::menu::screen_alone("Trophies"));
        }), {}});
        pages.push_back({"des-display", 1280, 720, false, 1.f, false, in_band([] { open_settings("Display", false); }), {}});
        pages.push_back({"des-list", 1280, 720, false, 1.f, false,
                         in_band([] { open_settings_row("Display", "Aspect ratio", Command::Confirm); }), {}});
        pages.push_back({"des-list-scrolls", 1280, 720, false, 1.f, false,
                         in_band([] { open_settings_row("Network", "Your glow colour", Command::Confirm); }), {}});
        pages.push_back({"des-help", 1280, 720, false, 1.f, false,
                         in_band([] { open_settings_row("Display", "Display mode", Command::Help); }), {}});
        pages.push_back({"des-preview", 1280, 720, false, 1.f, false,
                         in_band([] { open_settings_row("Picture", "Render resolution", Command::Preview); }), {}});
        // Preview from Settings on its own, as the start screen opens it: the strip without the page's frame.
        pages.push_back({"des-preview-start", 1280, 720, false, 1.f, false,
                         in_band([] { open_settings_row("Picture", "Render resolution", Command::Preview, true); }), {}});
        pages.push_back({"des-reopen", 1280, 720, false, 1.f, false,
                         in_band([] { reopen_settings("Picture", "Depth of field"); }), {}});
        pages.push_back({"des-compare", 1280, 720, false, 1.f, false,
                         in_band([] { open_settings_row("Picture", "Render resolution", Command::Compare); }), {}});
        pages.push_back({"des-prelaunch", 1280, 720, false, 1.f, false, in_band([] { open_settings("", true); }), {}});
        pages.push_back({"des-start", 1280, 720, false, 1.f, false,
                         in_band([] { ui::push_document(std::make_unique<ui::Prelaunch>()); }), {}});
        pages.push_back({"des-tall", 1920, 1200, false, 1.f, false, in_band([] { open_settings("Network", false); }), {}});
        // A wide window: the bands span it, their contents and the rows keep to the centred column.
        pages.push_back({"des-wide", 2560, 1080, false, 1.f, false, in_band([] { open_settings("Display", false); }), {}});
        // Rows that open something (the word in the box) and empty texts (Not set).
        pages.push_back({"des-network", 1280, 720, false, 1.f, false, in_band([] { open_settings("Network", false); }), {}});
        // Every tab in a window tall enough for all its rows (des-tab-display, des-tab-game...), to set beside Alpha
        // UI's.
        for (const ui::catalog::TabDesc& t : ui::catalog::tabs()) {
            std::string name = "des-tab-";
            for (const char c : t.title)
                name += c == ' ' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            pages.push_back({name, 1280, 1240, false, 1.f, false, in_band([title = t.title] { open_settings(title, false); }), {}});
        }
        // A stick's deadzone (Down from the row above it): its picture beside the row. Typing a value in its box.
        pages.push_back({"des-stick", 1280, 720, false, 1.f, false,
                         in_band([] { open_settings_row("Controls", "Vibration", Command::Down); }), {}});
        pages.push_back({"des-typing", 1280, 720, false, 1.f, false,
                         in_band([] { open_settings_row("Network", "Online name", Command::Confirm); }), {}});
        pages.push_back({"des-report-ack", 1280, 720, false, 1.f, false, in_band([] {
            open_menu(false);
            ui::with_zip_ack(nullptr);
        }), {}});
        // A mod profile's plugins (last: mods::apply runs for them): one allowed and running, one not allowed yet
        // (focused, its whole note in the summary), one that isn't there; and the warning before allowing one.
        pages.push_back({"des-mods-plugins", 1280, 720, false, 1.f, false,
                         in_band([] { open_mods_plugins("new_rules.dll", false); }), {}});
        pages.push_back({"des-mods-plugins-ask", 1280, 720, false, 1.f, false,
                         in_band([] { open_mods_plugins("new_rules.dll", true); }), {}});
    }
    // Alpha UI's Mods window with the same plugins (a card each, under the mods).
    pages.push_back({"mods-plugins", 1280, 720, false, 1.f, false, [] {
        use_look("alpha");
        open_mods_plugins("", false);
    }, {}});
    // The memory meter and a limit a mod reached (mods_limits.hpp), with stand-in numbers (ui_render_compare_stubs.cpp):
    // the Mods page's summary in the DeS look, the window's in Alpha UI. (After the pages above: the limit stays.)
    pages.push_back({"des-mods-meter", 1280, 720, false, 1.f, false, [] {
        use_look("des");
        meter_standin();
        open_mods_plugins("", false);
    }, {}});
    pages.push_back({"mods-meter", 1280, 720, false, 1.f, false, [] {
        use_look("alpha");
        meter_standin();
        open_mods_plugins("", false);
    }, {}});
    pages.push_back({"clip", 1280, 720, false, 1.f, false, [] { open_rml(kClipPage); }, {}, true});
    pages.push_back({"look-primitives", 1280, 720, false, 1.f, false, [] { open_rml(kLookPage); }, {}});
    pages.push_back({"filters", 1280, 720, false, 1.f, false, [] { open_rml(kFilterPage); }, {}, true});
    pages.push_back({"filters-odd-size", 1001, 563, false, 1.f, false, [] { open_rml(kFilterPage); }, {}, true});
    pages.push_back({"hdr-settings", 1280, 720, true, 2.5f, true, [] { open_settings("Interface", false); }, {}});
    pages.push_back({"hdr-filters", 1280, 720, true, 1.8f, false, [] { open_rml(kFilterPage); }, {}, true});
    pages.push_back({"hdr-clip", 1280, 720, true, 3.0f, true, [] { open_rml(kClipPage); }, {}, true});
    if (models) {
        pages.push_back({"models", 1280, 720, false, 1.f, false, [] { open_rml(kModelPage); }, draw_models, true});
        pages.push_back({"hdr-models", 1280, 720, true, 2.0f, true, [] { open_rml(kModelPage); }, draw_models, true});
    } else {
        std::printf("models: PS3_VFS_ROOT is not set, so no models page\n");
    }
    if (!only.empty())  // --page: the pages whose names hold it
        pages.erase(std::remove_if(pages.begin(), pages.end(), [&](const Page& p) { return p.name.find(only) == std::string::npos; }),
                    pages.end());

    Targets targets;
    int failures = 0, steady_only = 0;
    std::vector<uint8_t> pixels[kRenderers];
    int dummy = 0;
    for (const Page& p : pages) {
        if (targets.w != p.w || targets.h != p.h || targets.hdr != p.hdr) {
            ui::host::release_buffers();
            for (auto& [res, t] : named) gpu_texture_destroy(gdev, t.first, 0);  // (its renderer is past them)
            named.clear();
            targets.destroy(d);
            if (!targets.create(d, p.w, p.h, p.hdr)) {
                std::fprintf(stderr, "ui_render_compare: no %dx%d targets\n", p.w, p.h);
                return 2;
            }
            const ui::gpu::BackBuffer b = back_buffers(targets.target[kCore], 0);
            core_d3d12.target = b.texture;
            core_d3d12.format = b.format;
            core_d3d12.w = b.width;
            core_d3d12.h = b.height;
#if defined(URC_VULKAN)
            if (vdev) {
                vkt.destroy();
                if (!vkt.create(p.w, p.h, p.hdr, targets.bg)) {
                    std::fprintf(stderr, "ui_render_compare: no %dx%d Vulkan targets\n", p.w, p.h);
                    return 2;
                }
                core_vk.target = vkt.target.id;
                core_vk.format = vkt.format;
                core_vk.w = p.w;
                core_vk.h = p.h;
            }
#endif
        }
        for (int i = 0; i < kRenderers; i++) tee->targets[i] = targets.target[i];
        ui::host::set_hdr(p.hdr_scale, p.hdr_srgb);
        unsigned long long before[URC_RENDERERS][URC_COUNT];
        std::memcpy(before, g_urc_count, sizeof before);
        const int mismatches = tee->mismatches;
        use_look("alpha");
        p.open();
        tee->before_end = p.draws;
        uint64_t diff[kRenderers] = {}, drawn = 0, changed[kRenderers] = {};
        int first_x = -1, first_y = -1, first_r = 0;
        // Where a renderer's own picture changed from one frame to the next, and where the renderers' pictures
        // differed. Some GPUs do not draw every frame of a still page alike (today's renderer's models on its MSAA
        // layers, on an NVIDIA GPU: a few pixels in a hundred frames, by one step): on a still page (p.still) a pixel
        // where the renderers differ but some renderer's own picture changed between frames drawn alike is the GPU's
        // doing; one where they differ and every renderer drew it the same in every frame is a difference of the code
        // (render_gpu.cpp's). WARP draws alike every time.
        std::vector<uint8_t> previous[kRenderers], unsteady, differs;
        for (int f = 0; f < frames; f++) {
            clock.now += 1.0 / 60.0;
            targets.fill(d);
#if defined(URC_VULKAN)
            if (vdev) vkt.fill();
#endif
            core_d3d12.begin();
            ui::update();
            ui::host::render(&dummy, 0, p.w, p.h, nullptr);
            core_d3d12.end();
            targets.read(d, pixels);
            const size_t px = p.hdr ? 8 : 4, npx = size_t(p.w) * size_t(p.h);
            unsteady.resize(npx);
            differs.resize(npx);
            for (int i = 0; i < kRenderers; i++) {
                if (f >= 1 && previous[i].size() == pixels[i].size())
                    for (size_t q = 0; q < npx; q++)
                        if (std::memcmp(&previous[i][q * px], &pixels[i][q * px], px) != 0) {
                            changed[i]++;
                            unsteady[q] = 1;
                        }
                previous[i] = pixels[i];
            }
            if (probe_x >= 0 && probe_x < p.w && probe_y >= 0 && probe_y < p.h) {  // --probe: one pixel in each frame
                std::printf("  frame %d (%d, %d):", f, probe_x, probe_y);
                for (int i = 0; i < kRenderers; i++) {
                    std::printf("  %s", kRendererName[i]);
                    for (size_t b = 0; b < px && !pixels[i].empty(); b++)
                        std::printf(" %u", unsigned(pixels[i][(size_t(probe_y) * size_t(p.w) + size_t(probe_x)) * px + b]));
                }
                std::printf("\n");
            }
            for (int i = 1; i < kRenderers; i++) {
                if (pixels[i].size() != pixels[0].size() || pixels[0].empty()) {
                    diff[i] += 1;
                    continue;
                }
                int shown = 0;
                for (size_t k = 0; k < pixels[0].size(); k++)
                    if (pixels[i][k] != pixels[0][k]) {
                        const int x = int((k / px) % size_t(p.w)), y = int((k / px) / size_t(p.w));
                        if (i != kControl) differs[k / px] = 1;
                        if (!diff[i]++ && first_x < 0 && i != kControl) {
                            first_x = x;
                            first_y = y;
                            first_r = i;
                        }
                        if (verbose && shown++ < 8)
                            std::printf("  frame %d %s byte %zu of (%d, %d): %u, d3d12 %u\n", f, kRendererName[i],
                                        k % px, x, y, unsigned(pixels[i][k]), unsigned(pixels[0][k]));
                    }
            }
            if (f + 1 == frames) {  // what the UI drew over the background, for a page that shows something
                for (size_t k = 0; k < pixels[0].size() && k < targets.bg.size(); k += px)
                    drawn += std::memcmp(&pixels[0][k], &targets.bg[k], px) != 0;
                // The renderers' own read backs of their last frames (vk-core's after its picture is read).
                std::vector<unsigned char> rb[kRenderers + 1];
                bool rb_ok = true;
#if defined(URC_VULKAN)
                std::vector<uint8_t> vk_pixels;
                const bool vk_read = vdev && vkt.read(vk_pixels);
#endif
                tee->each([&](int i, ui::Renderer&) { rb_ok = tee->read_one(i, p.w, p.h, rb[i]) && rb_ok; });
                for (int i = 1; i < kRenderers; i++)
                    if (!rb_ok || rb[i] != rb[0]) diff[i] += 1;
#if defined(URC_VULKAN)
                // vk-core's picture and read back beside today's renderer's, for halimg.py --mode vk.
                if (!vk_dir.empty() && vdev) {
                    if (!vk_read || rb[kVk].empty()) std::printf("  vk-core: no picture read back\n");
                    if (p.hdr) {
                        write_hdrp(vk_dir / "d3d12" / (p.name + ".hdrp"), pixels[0], p.w, p.h);
                        if (vk_read) write_hdrp(vk_dir / "vk" / (p.name + ".hdrp"), vk_pixels, p.w, p.h);
                    } else {
                        write_bmp(vk_dir / "d3d12" / (p.name + ".bmp"), pixels[0], p.w, p.h);
                        if (vk_read) write_bmp(vk_dir / "vk" / (p.name + ".bmp"), vk_pixels, p.w, p.h);
                    }
                    write_bmp(vk_dir / "d3d12" / (p.name + "-readback.bmp"), rb[0], p.w, p.h);
                    if (!rb[kVk].empty()) write_bmp(vk_dir / "vk" / (p.name + "-readback.bmp"), rb[kVk], p.w, p.h);
                }
#endif
                if (!bmp.empty() && rb_ok) {
                    write_bmp(bmp / (p.name + ".bmp"), rb[0], p.w, p.h);
                    for (int i = 1; i < kRenderers; i++)
                        if (diff[i]) write_bmp(bmp / (p.name + "-" + kRendererName[i] + ".bmp"), rb[i], p.w, p.h);
                }
                if (!rml.empty() && !write_rml(rml / (p.name + ".txt")))
                    std::fprintf(stderr, "ui_render_compare: %s's elements were not written\n", p.name.c_str());
            }
        }
        close_pages();
        tee->before_end = {};
        const int page_mismatches = tee->mismatches - mismatches;
        bool counts_same = true;
        for (int k = 0; k < URC_COUNT; k++)
            for (int i = 1; i < kRenderers; i++)
                if (i != kCore || (k != URC_RESET && k != URC_CLOSE))  // (gpu-core's recorder is the core's)
                    counts_same = counts_same && g_urc_count[i][k] - before[i][k] == g_urc_count[0][k] - before[0][k];
        size_t differ_px = 0, steady_differ_px = 0, unsteady_px = 0;
        for (size_t q = 0; q < differs.size(); q++) {
            differ_px += differs[q];
            steady_differ_px += differs[q] && !unsteady[q];
            unsteady_px += unsteady[q];
        }
        const bool every_frame = !diff[1] && !diff[2] && !diff[kCore];
        // (a still page only: its frames are drawn alike, so a change between them is the GPU's)
        const bool device_only = p.still && differ_px && !steady_differ_px;
        const bool same = (every_frame || device_only) && !page_mismatches && counts_same;
        failures += !same;
        steady_only += same && !every_frame;
        std::printf("page %-20s %4dx%-4d %s  frames %d  drawn %llu px  differing bytes: gpu %llu, gpu-dev %llu, "
                    "gpu-core %llu (d3d12-again %llu)  %s\n",
                    p.name.c_str(), p.w, p.h, p.hdr ? "FP16" : "RGBA8", frames, (unsigned long long)drawn,
                    (unsigned long long)diff[1], (unsigned long long)diff[2], (unsigned long long)diff[kCore],
                    (unsigned long long)diff[kControl],
                    !same ? "DIFFERENT" : every_frame ? "SAME" : "SAME where the GPU draws alike (it varies between frames)");
        if (first_x >= 0)
            std::printf("  first difference: %s at (%d, %d)\n", kRendererName[first_r], first_x, first_y);
        if (p.still && (unsteady_px || differ_px))
            std::printf("  still page: own changes between frames (px) d3d12 %llu, gpu %llu, gpu-dev %llu, gpu-core %llu, "
                        "d3d12-again %llu, at %zu px; renderers differ at %zu px, %zu of them where every renderer drew "
                        "alike in every frame\n",
                        (unsigned long long)changed[0], (unsigned long long)changed[1], (unsigned long long)changed[2],
                        (unsigned long long)changed[kCore], (unsigned long long)changed[kControl], unsteady_px, differ_px,
                        steady_differ_px);
        if (page_mismatches) std::printf("  %d calls whose results differed between the renderers\n", page_mismatches);
        std::printf("  %-34s %10s %10s %10s %10s %12s\n", "calls", kRendererName[0], kRendererName[1], kRendererName[2],
                    kRendererName[3], kRendererName[4]);
        for (int k = 0; k < URC_COUNT; k++) {
            unsigned long long n[kRenderers];
            for (int i = 0; i < kRenderers; i++) n[i] = g_urc_count[i][k] - before[i][k];
            if (!n[0] && !n[1] && !n[2] && !n[3] && !n[4]) continue;
            const bool core_own = k == URC_RESET || k == URC_CLOSE;
            std::printf("  %-34s %10llu %10llu %10llu %10llu %12llu%s\n", g_urc_name[k], n[0], n[1], n[2], n[3], n[4],
                        n[1] == n[0] && n[2] == n[0] && (n[3] == n[0] || core_own) && n[4] == n[0] ? ""
                                                                                                     : "  <- differs");
        }
        std::fflush(stdout);
    }

    ui::shutdown();
    ui::host::shutdown();
    for (auto& [res, t] : named) gpu_texture_destroy(gdev, t.first, 0);
    named.clear();
    gpu_destroy(gdev);
    targets.destroy(d);
    urc_hooks_remove();
    d.destroy();
    int vk_messages = 0;
#if defined(URC_VULKAN)
    if (vdev) {
        vkt.destroy();
        gpu_destroy(vdev);
        vk_messages = int(gpu_vk_n_validation_all);
        std::printf("vk-core: %d messages of the validation layer%s\n", vk_messages,
                    vk_dir.empty() ? "" : "; pictures for halimg.py --mode vk in --vk's d3d12 and vk folders");
    }
#endif
    std::printf("%s: %d of %zu pages differ; %d the same in their steady pictures only\n",
                failures || vk_messages ? "FAILED" : "PASSED", failures, pages.size(), steady_only);
    return failures || vk_messages ? 1 : 0;
}
