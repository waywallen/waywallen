export module waywallen.vui_ui:playlists.editor;
import :backend.plugin_translation;
import :backend.renderer_plugins;
import :images.thumbnails;
import :library.filter_options;
import :playlists.edit_feed;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct PlaylistEditorActions {
    mat::ClickAction close;
    cx::Action<void(PlaylistEditDraft)> save;
    cx::Action<void(PlaylistSmartSelection)> preview;
    mat::ClickAction more;
};

export auto playlist_edit_notice(PlaylistEditNotice notice, ref<str> locale) -> String;

export [[vui::compose]]
auto playlist_editor(Size window, PlaylistEditSnapshot::Ptr state,
                     RendererPluginsSnapshot::Ptr types, ThumbnailStore *images, Scalar scale,
                     PlaylistEditorActions actions, PluginTranslations::Ptr translations,
                     FilterOptionsView filter_options = {}) -> cx::Element;
} // namespace waywallen::vui_ui
