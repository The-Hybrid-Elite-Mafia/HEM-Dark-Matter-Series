// HEM Dark Matter Series - faceplate in a host's editor window (see PanelWindow.hpp). Windows only.
#include "dm/plugin/PanelWindow.hpp"

#include "hybrid/ui/Faceplate.hpp"
#include "hybrid/ui/FontAtlas.hpp"
#include "hybrid/ui/GlWindow.hpp"
#include "hybrid/ui/Parts.hpp"
#include "hybrid/ui/Renderer.hpp"


#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <optional>

namespace dm::plugin {

namespace {
struct SharedArt {
    std::mutex mutex;
    std::filesystem::path dir;
    std::optional<hc::ui::FontSet> fonts;
    std::optional<hc::ui::PartsAtlas> parts;
    std::optional<hc::ui::Image> frame;   // Steven's board art (3840 x 2160)
    bool hem = false;                     // his parts sheet is in the atlas
};
SharedArt& shared() {
    static SharedArt s;
    return s;
}
bool loadShared(const std::filesystem::path& assets, hc::ui::FontSet& fonts, hc::ui::PartsAtlas& parts, hc::ui::Image& frameArt,
                bool& hem, std::string* error) {
    SharedArt& s = shared();
    std::lock_guard lock(s.mutex);
    if (!s.fonts || !s.parts || !s.frame || s.dir != assets) {
        auto f = hc::ui::FontSet::load(assets / "fonts", error);
        if (!f) return false;
        auto art = hc::ui::loadFaceplateArt(assets / "faceplates" / "Main-Faceplate.png", error);
        if (!art) return false;
        auto fr = hc::ui::loadImageFile(assets / "faceplates" / "HEM-Board-4K.jpg", error);
        if (!fr) return false;
        const hc::ui::HemPartImages hp = hc::ui::loadHemParts(assets / "parts");
        s.hem = hp.complete();
        s.parts = hc::ui::buildPartsAtlas(art->master, s.hem ? &hp : nullptr);
        s.fonts = std::move(*f);
        s.frame = std::move(*fr);
        s.dir = assets;
    }
    fonts = *s.fonts;
    parts = *s.parts;
    frameArt = *s.frame;
    hem = s.hem;
    return true;
}
} // namespace

struct PanelWindow::Impl {
    hc::ui::GlWindow window;
    hc::ui::Renderer renderer;
    hc::ui::FontAtlas font;
    hc::ui::Canvas canvas;
    const ui::PanelDef* def = nullptr;
    PanelWindow* owner = nullptr;
    bool pendingRescale = false;
    ui::PanelBinding* binding = nullptr;
    std::unique_ptr<ui::PanelController> controller;
    std::unique_ptr<ui::PanelView> view;
    bool open = false;
    hc::ui::FontSet fonts;
    hc::ui::Image   frameArt;
    float fontScale = 0.0f, plateScale = 0.0f;
    bool  plateStale = false;
    std::chrono::steady_clock::time_point resizedAt{};
    int hostW = 0, hostH = 0;   // the host's size for the editor (Windows: pixels; macOS: points)

    // text is drawn both at frame scale (top strip, side panels) and at the plug-in's scale: bake for the larger
    bool bakeFont(std::string* error) {
        if (!font.bake(fonts, canvas.scale * std::max(1.0f, def->frame.s))) { if (error) *error = "could not bake the font atlas"; return false; }
        fontScale = canvas.scale;
        return renderer.setFont(font, error);
    }
    bool buildPlate(std::string* error) {
        const float ppu = std::min(canvas.scale, 4096.0f / ui::frame::kW);
        if (!renderer.setPanel(hc::ui::buildMips(hc::ui::premultiply(ui::renderPlate(*def, ppu, frameArt))), error)) return false;
        plateScale = canvas.scale;
        plateStale = false;
        return true;
    }
    void restatic() {
        renderer.beginStatic(canvas);
        renderer.panel({0, 0, ui::frame::kW, ui::frame::kH});
        renderer.endStatic();
    }

    void frame() {
        if (!open) return;
        window.makeCurrent();
        if (plateStale && std::chrono::steady_clock::now() - resizedAt > std::chrono::milliseconds(300)) {
            std::string err;   // resizing has settled: redraw the faceplate sharp at the new size
            if (buildPlate(&err)) restatic();
            plateStale = false;
        }
        for (const hc::ui::InputEvent& e : window.takeEvents()) {
            const hc::ui::Canvas content = ui::contentCanvas(canvas, *def);   // the controller works in the plug-in's own units
            const float x = content.toDesignX(e.x), y = content.toDesignY(e.y);
            switch (e.type) {
            case hc::ui::InputEvent::Type::MouseDown: controller->mouseDown(x, y, e.doubleClick, e.fine); break;
            case hc::ui::InputEvent::Type::MouseMove: controller->mouseMove(x, y, e.fine); break;
            case hc::ui::InputEvent::Type::MouseUp: controller->mouseUp(x, y); break;
            case hc::ui::InputEvent::Type::Wheel: controller->wheel(x, y, e.wheel, e.fine); break;
            case hc::ui::InputEvent::Type::Resize: pendingRescale = true; break;   // other pixel density (Mac Retina <-> normal)
            default: break;
            }
        }
        if (pendingRescale) {
            pendingRescale = false;
            window.restoreContext();
            if (owner) owner->rescale();
            window.makeCurrent();
        }
        renderer.beginFrame(canvas);
        view->draw(renderer, *binding, *controller);
        renderer.endFrame(0);
        window.swap();
        window.restoreContext();
    }
};

PanelWindow::PanelWindow() : impl_(std::make_unique<Impl>()) {}
PanelWindow::~PanelWindow() { close(); }

// Every plug-in sits in the same HEM frame (3840 x 2160 frame pixels), so every editor window is 16:9.
void PanelWindow::sizeFor(const ui::PanelDef&, float scale, int& w, int& h) noexcept {
    w = std::max(320, static_cast<int>(std::lround(ui::frame::kW * scale)));
    h = std::max(180, static_cast<int>(std::lround(ui::frame::kH * scale)));
}

float PanelWindow::defaultScale(const ui::PanelDef&) noexcept {
    int workW = 0, workH = 0;
    float display = 1.0f;   // Windows: DPI / 96; macOS: 1 (sizes are points, Retina is the window's job)
    const bool haveWork = hc::ui::GlWindow::workArea(workW, workH, display);
    float scale = 0.45f * display;
    if (haveWork) {
        const float fitW = 0.9f * static_cast<float>(workW) / ui::frame::kW;
        const float fitH = 0.85f * static_cast<float>(workH) / ui::frame::kH;   // like the other HEM sets: room for the host's title bar and buttons
        scale = std::max(0.15f, std::min({scale, fitW, fitH}));
    }
    return scale;
}

bool PanelWindow::open(void* parentHwnd, const ui::PanelDef& def, ui::PanelBinding& binding, const std::filesystem::path& assets,
                       float scale, std::string* error) {
    close();
    Impl& m = *impl_;
    int w = 0, h = 0;
    sizeFor(def, scale, w, h);
    if (!m.window.createChild(parentHwnd, w, h, error)) return false;
    auto fail = [&] { m.window.restoreContext(); close(); return false; };
    m.owner = this;
    m.hostW = w;
    m.hostH = h;
    // w × h are the host's units; the drawable is backingScale() times that (2 on a Retina Mac, 1 on Windows).
    const float bs = m.window.backingScale();
    const int pw = std::max(1, static_cast<int>(std::lround(static_cast<float>(w) * bs)));
    const int ph = std::max(1, static_cast<int>(std::lround(static_cast<float>(h) * bs)));
    hc::ui::PartsAtlas parts;
    bool hem = false;
    if (!loadShared(assets, m.fonts, parts, m.frameArt, hem, error)) return fail();
    if (!m.renderer.init(4, error) || !m.renderer.setParts(parts, error)) return fail();
    m.def = &def;
    m.binding = &binding;
    m.controller = std::make_unique<ui::PanelController>(def, binding);
    m.view = std::make_unique<ui::PanelView>(def);
    m.view->setHemParts(hem);
    m.canvas = ui::frameCanvas(static_cast<float>(pw), static_cast<float>(ph));   // frame pixels -> window
    if (!m.bakeFont(error)) return fail();
    if (!m.buildPlate(error)) return fail();
    if (!m.renderer.setTargetSize(pw, ph, error)) return fail();
    m.restatic();
    m.window.restoreContext();
    m.open = true;
    m.window.setTimer(33, [this] { impl_->frame(); });
    return true;
}

void PanelWindow::close() noexcept {
    Impl& m = *impl_;
    if (m.window.nativeHandle()) {
        m.window.makeCurrent();
        m.renderer.shutdown();
        m.window.restoreContext();
    }
    m.window.destroy();
    m.view.reset();
    m.controller.reset();
    m.open = false;
}

bool PanelWindow::isOpen() const noexcept { return impl_->open; }

void PanelWindow::rescale() {
    Impl& m = *impl_;
    const int w = m.hostW, h = m.hostH;
    m.hostW = m.hostH = 0;
    if (w > 0 && h > 0) resize(w, h);
}

void PanelWindow::resize(int w, int h) {
    Impl& m = *impl_;
    w = std::max(64, w);
    h = std::max(36, h);
    if (!m.open) return;
    const float bs = m.window.backingScale();
    const int pw = std::max(1, static_cast<int>(std::lround(static_cast<float>(w) * bs)));
    const int ph = std::max(1, static_cast<int>(std::lround(static_cast<float>(h) * bs)));
    m.hostW = w;
    m.hostH = h;
    if (pw == static_cast<int>(m.canvas.pixelW) && ph == static_cast<int>(m.canvas.pixelH)) return;
    m.window.makeCurrent();
    m.window.resizeChild(w, h);
    m.canvas = ui::frameCanvas(static_cast<float>(pw), static_cast<float>(ph));
    std::string err;
    if (m.canvas.scale > m.fontScale * 1.06f || m.canvas.scale < m.fontScale * 0.8f) (void)m.bakeFont(&err);
    (void)m.renderer.setTargetSize(pw, ph, &err);
    m.restatic();
    m.plateStale = std::fabs(m.canvas.scale / std::max(1e-6f, m.plateScale) - 1.0f) > 0.15f;
    m.resizedAt = std::chrono::steady_clock::now();
    m.window.restoreContext();
}

} // namespace dm::plugin
