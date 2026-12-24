use cowriter_desktop::app::CowriterApp;
use cowriter_desktop::assets::Assets;
use cowriter_desktop::theme;
use gpui_kit::component::TitleBar;
use gpui_kit::{AppContext as _, Bounds, TaskExt as _, WindowBounds, WindowDecorations, WindowOptions, px, size};

fn main() {
    gpui_kit::application().with_assets(Assets).run(|cx| {
        gpui_kit::init(cx);
        theme::init(cx);
        cowriter_desktop::motion::init(cx);
        cowriter_desktop::actions::bind_keys(cx);
        cowriter_desktop::views::work::editor::bind_keys(cx);
        cowriter_desktop::views::work::latex_editor::bind_keys(cx);
        cx.on_window_closed(|cx, _| {
            if cx.windows().is_empty() {
                cx.quit();
            }
        })
        .detach();

        let options = WindowOptions {
            window_bounds: Some(WindowBounds::Windowed(Bounds::centered(None, size(px(1280.), px(800.)), cx))),
            window_min_size: Some(size(px(900.), px(640.))),
            window_decorations: Some(WindowDecorations::Client),
            app_id: Some("com.cowriter.desktop".into()),
            ..TitleBar::window_options()
        };
        gpui_kit::open_window(options, cx, |window, cx| {
            theme::sync_appearance(window, cx);
            cx.new(|cx| CowriterApp::new(window, cx))
        })
        .detach_and_log_err(cx);
    });
}
