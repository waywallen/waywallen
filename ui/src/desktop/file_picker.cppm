export module waywallen.vui_ui:desktop.file_picker;
import :desktop.external_link;
import liimage;
import rstd;
import vui;
import vui.host;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::RuntimeHandle;
using rstd::async::coro;
using rstd::sync::Arc;
using rstd::sync::Mutex;

namespace waywallen::vui_ui {
namespace host = vui::host;

export enum class FilePickerKind { File,
                                   Directory,
                                   Image };

export struct FilePickerOptions {
    String title, filter_label, pattern, all_files_label;
    FilePickerKind kind { FilePickerKind::File };
};

using FilePickerResult = Result<Option<String>, String>;

namespace {
auto chooser_options(FilePickerOptions options) -> host::FileChooserOptions {
    host::FileChooserOptions chooser { .title = rstd::move(options.title) };
    if (options.kind == FilePickerKind::Directory) {
        chooser.mode = host::FileChooserMode::Directory;
        return chooser;
    }
    using Kind = host::FileChooserFilterKind;
    host::FileChooserFilter filter { .label = rstd::move(options.filter_label) };
    if (options.kind == FilePickerKind::Image) {
        filter.patterns.push(host::FileChooserPattern { Kind::MimeType, "image/png"_Str });
        filter.patterns.push(host::FileChooserPattern { Kind::MimeType, "image/jpeg"_Str });
        filter.patterns.push(host::FileChooserPattern { Kind::MimeType, "image/bmp"_Str });
        filter.patterns.push(host::FileChooserPattern { Kind::MimeType, "image/gif"_Str });
    } else if (!options.pattern.is_empty() && !filter.label.is_empty()) {
        filter.patterns.push(host::FileChooserPattern { Kind::Glob, rstd::move(options.pattern) });
    }
    if (!filter.patterns.is_empty())
        chooser.filters.push(rstd::move(filter));
    if (!options.all_files_label.is_empty()) {
        host::FileChooserFilter all { .label = rstd::move(options.all_files_label) };
        all.patterns.push(host::FileChooserPattern { Kind::Glob, "*"_Str });
        chooser.filters.push(rstd::move(all));
    }
    return chooser;
}

auto valid_scene_image(ref<str> uri) -> bool {
    const auto path = local_file_path(uri);
    if (!path)
        return false;
    const auto native = rstd::path::PathBuf::from(path->as_str());
    auto file = rstd::fs::File::options().read(true).nonblock(true).open(native.as_path());
    if (!file)
        return false;
    const auto metadata = file->metadata();
    if (!metadata || !metadata->is_file())
        return false;
    auto image = liimage::Image::open(rstd::move(file).unwrap(), { .require_jpeg_eof = true });
    if (!image)
        return false;
    const auto format = image->info().format;
    if (format != liimage::Format::Png && format != liimage::Format::Jpeg &&
        format != liimage::Format::Bmp && format != liimage::Format::Gif)
        return false;
    auto region = rstd::move(image).unwrap().region();
    return region && region->finish().is_ok();
}
} // namespace

export class DesktopFilePicker {
    using Inbox = Arc<Mutex<Option<FilePickerResult>>>;
    struct Pending {
        vui::Serial ticket;
        FilePickerKind kind;
        Inbox result;
    };

    DesktopRequests &desktop_;
    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    Option<Pending> pending_;

    static auto validate_image(String uri, Inbox result, vui::FrameWaker wake) -> coro<void> {
        // Preserve escapes for the scene renderer, including filenames with literal %20.
        auto validation = rstd::async::spawn_blocking([uri = rstd::move(uri)]() mutable {
            return valid_scene_image(uri.as_str()) ? Some(rstd::move(uri)) : None<String>();
        });
        FilePickerResult reply = Err("Could not open the selected image."_Str);
        if (validation) {
            auto checked = co_await rstd::move(validation).unwrap();
            if (checked && *checked)
                reply = Ok(rstd::move(checked).unwrap());
            else
                reply = Err("Choose a readable PNG, JPEG, BMP, or GIF image."_Str);
        }
        *result->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    void complete(FilePickerResult result) {
        *pending_->result->lock().unwrap() = Some(rstd::move(result));
    }

  public:
    DesktopFilePicker(DesktopRequests &desktop, RuntimeHandle runtime, vui::FrameWaker wake)
        : desktop_(desktop), runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    auto start(FilePickerOptions options) -> u64 {
        if (pending_)
            return {};
        const auto ticket = desktop_.next();
        pending_.insert(Pending { ticket, options.kind, Inbox::make(None()) });
        if (!desktop_.window.request_file_chooser(ticket, chooser_options(rstd::move(options))))
            complete(Err("Could not start the file chooser."_Str));
        (void)wake_.request();
        return u64(ticket);
    }

    void receive(vui::Serial ticket, const host::FileChooserResult &result) {
        if (!pending_ || pending_->ticket != ticket)
            return;
        if (!result) {
            if (result.as_ref().unwrap_err() == host::DesktopPortalError::Cancelled)
                complete(Ok(None<String>()));
            else
                complete(Err("The file chooser could not complete the request."_Str));
            return;
        }
        if (result->len() == usize(1)) {
            const auto &uri = (*result)[usize()];
            if (pending_->kind == FilePickerKind::Image) {
                (void)runtime_.spawn(validate_image(uri.clone(), pending_->result.clone(), wake_));
                return;
            }
            if (auto path = local_file_path(uri.as_str())) {
                complete(Ok(rstd::move(path)));
                return;
            }
        }
        complete(Err(pending_->kind == FilePickerKind::Directory ? "The file chooser did not return a local folder."_Str
                                                                  : "The file chooser did not return a local file."_Str));
    }

    auto drain() -> Option<FilePickerResult> {
        if (!pending_)
            return None();
        auto result = pending_->result->lock().unwrap()->take();
        if (result)
            pending_ = None();
        return result;
    }

    bool busy() const { return bool(pending_); }
    void cancel() {
        if (auto pending = pending_.take()) {
            (void)desktop_.window.cancel_desktop_request(pending->ticket);
            (void)wake_.request();
        }
    }
    auto cancel(u64 ticket) -> bool {
        if (!pending_ || u64(pending_->ticket) != ticket)
            return false;
        cancel();
        return true;
    }
};
} // namespace waywallen::vui_ui
