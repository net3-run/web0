#include "web0/client/file_dialog.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/files/file_enumerator.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/memory/ref_counted.h"
#include "base/no_destructor.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "net/base/mime_util.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/shell_dialogs/select_file_dialog.h"
#include "ui/shell_dialogs/select_file_dialog_factory.h"
#include "ui/shell_dialogs/select_file_policy.h"
#include "ui/shell_dialogs/selected_file_info.h"
#include "web0/client/config.h"
#include "web0/web0_buildflags.h"

namespace web0 {

namespace {

// The files one folder upload hands the page: a larger folder is refused
// rather than enumerated without a bound.
constexpr size_t kMaxFolderUploadFiles = 65536;

// Takes the extensions of an entry of `accept`, as Blink gives the entry: an
// extension by its dot (`.png`), or a MIME type, whose extensions the engine
// of the network knows. Both come in the lower case.
void TakeExtensionLi(const std::u16string& accept,
                     std::vector<base::FilePath::StringType>* extension_li) {
  if (accept.starts_with(u'.')) {
    extension_li->push_back(
        base::FilePath::FromUTF16Unsafe(accept.substr(1)).value());
    return;
  }
  net::GetExtensionsForMimeType(base::UTF16ToUTF8(accept), extension_li);
}

// What the panel lets the user pick out of the `accept` of the page: the
// extensions its entries name, as one group, and every file beside them.
ui::SelectFileDialog::FileTypeInfo TypeInfoOf(
    const std::vector<std::u16string>& accept_li) {
  ui::SelectFileDialog::FileTypeInfo type_info;
  std::vector<base::FilePath::StringType> extension_li;
  for (const std::u16string& accept : accept_li) {
    TakeExtensionLi(accept, &extension_li);
  }
  if (!extension_li.empty()) {
    type_info.extensions.push_back(std::move(extension_li));
  }
  type_info.include_all_files = true;
  return type_info;
}

// The file at `path` as the page gets it: its name is the last of its path.
blink::mojom::FileChooserFileInfoPtr InfoOf(const base::FilePath& path) {
  blink::mojom::NativeFileInfoPtr info = blink::mojom::NativeFileInfo::New();
  info->file_path = path;
  info->display_name = path.BaseName().AsUTF16Unsafe();
  return blink::mojom::FileChooserFileInfo::NewNativeFile(std::move(info));
}

// The files under `dir`, down to the last one. Reads the disk: it is for a
// thread that may block.
std::vector<blink::mojom::FileChooserFileInfoPtr> FileLiUnder(
    const base::FilePath& dir) {
  std::vector<blink::mojom::FileChooserFileInfoPtr> file_li;
  base::FileEnumerator it(dir, /*recursive=*/true, base::FileEnumerator::FILES);
  for (base::FilePath path = it.Next(); !path.empty(); path = it.Next()) {
    if (file_li.size() == kMaxFolderUploadFiles) {
      LOG(WARNING) << "web0: file chooser, " << dir.AsUTF8Unsafe()
                   << " has more than " << kMaxFolderUploadFiles << " files";
      return {};
    }
    file_li.push_back(InfoOf(path));
  }
  return file_li;
}

// The name of a type of the system dialog, as the log has it.
std::string_view TypeNameOf(ui::SelectFileDialog::Type type) {
  switch (type) {
    case ui::SelectFileDialog::SELECT_OPEN_FILE:
      return "open";
    case ui::SelectFileDialog::SELECT_OPEN_MULTI_FILE:
      return "open multiple";
    case ui::SelectFileDialog::SELECT_UPLOAD_FOLDER:
      return "upload folder";
    case ui::SelectFileDialog::SELECT_FOLDER:
    case ui::SelectFileDialog::SELECT_EXISTING_FOLDER:
      return "open directory";
    case ui::SelectFileDialog::SELECT_SAVEAS_FILE:
      return "save";
    case ui::SelectFileDialog::SELECT_NONE:
      break;
  }
  return "";
}

// The type of the system dialog for a mode of the file chooser. Nothing for
// a mode the client leaves alone.
std::optional<ui::SelectFileDialog::Type> TypeOf(
    blink::mojom::FileChooserParams::Mode mode) {
  switch (mode) {
    case blink::mojom::FileChooserParams::Mode::kOpen:
      return ui::SelectFileDialog::SELECT_OPEN_FILE;
    case blink::mojom::FileChooserParams::Mode::kOpenMultiple:
      return ui::SelectFileDialog::SELECT_OPEN_MULTI_FILE;
    case blink::mojom::FileChooserParams::Mode::kUploadFolder:
      return ui::SelectFileDialog::SELECT_UPLOAD_FOLDER;
    // A folder alone and a file to save into are not for a page to ask a
    // dialog for here: the downloads are the client's own (0206).
    case blink::mojom::FileChooserParams::Mode::kOpenDirectory:
    case blink::mojom::FileChooserParams::Mode::kSave:
      return std::nullopt;
  }
}

}  // namespace

namespace {

// The name of a mode of the file chooser: the one of its dialog where it has
// one.
std::string_view ModeNameOf(blink::mojom::FileChooserParams::Mode mode) {
  switch (mode) {
    case blink::mojom::FileChooserParams::Mode::kOpen:
    case blink::mojom::FileChooserParams::Mode::kOpenMultiple:
    case blink::mojom::FileChooserParams::Mode::kUploadFolder:
      return TypeNameOf(*TypeOf(mode));
    case blink::mojom::FileChooserParams::Mode::kOpenDirectory:
      return TypeNameOf(ui::SelectFileDialog::SELECT_EXISTING_FOLDER);
    case blink::mojom::FileChooserParams::Mode::kSave:
      return TypeNameOf(ui::SelectFileDialog::SELECT_SAVEAS_FILE);
  }
  return "";
}

// What a dialog lets the user pick, in a line for the log.
std::string DialogLine(ui::SelectFileDialog::Type type,
                       const ui::SelectFileDialog::FileTypeInfo* type_info) {
  std::string line = std::string(TypeNameOf(type));
  if (type_info) {
    for (const auto& extension_li : type_info->extensions) {
      for (const base::FilePath::StringType& extension : extension_li) {
        line += " ." + extension;
      }
    }
  }
  return line;
}

}  // namespace

std::string FileChooserLine(const blink::mojom::FileChooserParams& params) {
  std::string line = std::string(ModeNameOf(params.mode));
  for (const std::u16string& accept : params.accept_types) {
    line += " " + base::UTF16ToUTF8(accept);
  }
  return line;
}

namespace {

// A dialog that comes up nowhere: what it would have asked is in the log,
// and the asker hears that nothing was chosen.
class LoggedDialog final : public ui::SelectFileDialog {
 public:
  LoggedDialog(Listener* listener, std::unique_ptr<ui::SelectFilePolicy> policy)
      : SelectFileDialog(listener, std::move(policy)) {}

 private:
  ~LoggedDialog() override = default;

  // Tells the asker, where it is still there.
  void SayCanceled() {
    if (listener_) {
      listener_->FileSelectionCanceled();
    }
  }

  // ui::SelectFileDialog:
  void SelectFileImpl(Type type,
                      const std::u16string& /* title */,
                      const base::FilePath& /* default_path */,
                      const FileTypeInfo* file_types,
                      int /* file_type_index */,
                      const base::FilePath::StringType& /* default_extension */,
                      gfx::NativeWindow /* owning_window */,
                      const GURL* /* caller */) override {
#if BUILDFLAG(WEB0_FILE_DIALOG)
    LOG(INFO) << "web0: file chooser, " << DialogLine(type, file_types);
#else
    LOG(INFO) << "web0: file chooser off, " << DialogLine(type, file_types);
#endif
    // The asker hears it on a later turn, as it would from a panel. It is the
    // dialog that is kept to then: the asker may be gone.
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&LoggedDialog::SayCanceled, base::RetainedRef(this)));
  }
  bool HasMultipleFileTypeChoicesImpl() override { return true; }

  // ui::BaseShellDialog:
  bool IsRunning(gfx::NativeWindow /* owning_window */) const override {
    return false;
  }
  void ListenerDestroyed() override { listener_ = nullptr; }
};

// The dialogs of the process: the one of the platform, or one that only says
// what it was asked for, where a test has no hand on a panel or the feature
// is off.
class DialogFactory final : public ui::SelectFileDialogFactory {
 public:
  DialogFactory() {
    // The default of the process, as long as this lives.
    RegisterAsDefault();
  }

  // ui::SelectFileDialogFactory:
  ui::SelectFileDialog* Create(
      ui::SelectFileDialog::Listener* listener,
      std::unique_ptr<ui::SelectFilePolicy> policy) override {
#if BUILDFLAG(WEB0_FILE_DIALOG)
    if (!GetConfig().test) {
      return ui::CreateSelectFileDialog(listener, std::move(policy));
    }
#endif
    return new LoggedDialog(listener, std::move(policy));
  }
};

}  // namespace

void InstallFileDialog() {
  static base::NoDestructor<DialogFactory> factory;
}

// static
void FileDialog::Decline(scoped_refptr<content::FileSelectListener> listener) {
  listener->FileSelectionCanceled();
}

// static
scoped_refptr<FileDialog> FileDialog::Make() {
  return base::WrapRefCounted(new FileDialog());
}

FileDialog::FileDialog() = default;

FileDialog::~FileDialog() = default;

void FileDialog::Ask(content::RenderFrameHost* frame,
                     scoped_refptr<content::FileSelectListener> listener,
                     const blink::mojom::FileChooserParams& params) {
  listener_ = std::move(listener);
  mode_ = params.mode;

  // A test has no hand on the panel: what it would ask for is in the log.
  if (GetConfig().test) {
    LOG(INFO) << "web0: file chooser, " << FileChooserLine(params);
    Done({}, base::FilePath());
    return;
  }
  const std::optional<ui::SelectFileDialog::Type> type = TypeOf(params.mode);
  if (!type) {
    LOG(WARNING) << "web0: file chooser, " << ModeNameOf(params.mode)
                 << " is not for a page";
    Done({}, base::FilePath());
    return;
  }
  content::WebContents* contents =
      content::WebContents::FromRenderFrameHost(frame);
  if (!contents) {
    Done({}, base::FilePath());
    return;
  }
  const ui::SelectFileDialog::FileTypeInfo type_info =
      TypeInfoOf(params.accept_types);
  dialog_ = ui::SelectFileDialog::Create(this, /*policy=*/nullptr);
  dialog_->SelectFile(*type, params.title, base::FilePath(),
                      type_info.extensions.empty() ? nullptr : &type_info, 1,
                      base::FilePath::StringType(),
                      contents->GetTopLevelNativeWindow());
}

void FileDialog::Cancel() {
  if (done_) {
    return;
  }
  // The page hears nothing more from the panel, and the panel goes with the
  // request: one asked for under it does not wait behind it. The dialog of
  // the platform closes what it has up once it is let go of.
  if (dialog_) {
    dialog_->ListenerDestroyed();
    dialog_ = nullptr;
  }
  Done({}, base::FilePath());
}

void FileDialog::FileSelected(const ui::SelectedFileInfo& file,
                              int /* index */) {
  if (mode_ == blink::mojom::FileChooserParams::Mode::kUploadFolder) {
    // The one file is the folder: what the page gets is what is under it.
    // Reading it can take a while, and is not for the thread of the window.
    // The request goes along to the reply: it is the one that ends it.
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(&FileLiUnder, file.file_path),
        base::BindOnce(&FileDialog::TakeDir, base::RetainedRef(this),
                       file.file_path));
    return;
  }
  // A list of one: its element is not for copying, so it is not a list in
  // braces.
  std::vector<blink::mojom::FileChooserFileInfoPtr> file_li;
  file_li.push_back(InfoOf(file.file_path));
  Done(std::move(file_li), base::FilePath());
}

void FileDialog::TakeDir(
    const base::FilePath& base_dir,
    std::vector<blink::mojom::FileChooserFileInfoPtr> file_li) {
  Done(std::move(file_li), base_dir);
}

void FileDialog::MultiFilesSelected(
    const std::vector<ui::SelectedFileInfo>& file_li) {
  std::vector<blink::mojom::FileChooserFileInfoPtr> info_li;
  for (const ui::SelectedFileInfo& file : file_li) {
    info_li.push_back(InfoOf(file.file_path));
  }
  Done(std::move(info_li), base::FilePath());
}

void FileDialog::FileSelectionCanceled() {
  Done({}, base::FilePath());
}

void FileDialog::Done(std::vector<blink::mojom::FileChooserFileInfoPtr> file_li,
                      const base::FilePath& base_dir) {
  if (done_) {
    // The request ended under the panel, or before it.
    return;
  }
  done_ = true;
  if (file_li.empty()) {
    listener_->FileSelectionCanceled();
  } else {
    listener_->FileSelected(std::move(file_li), base_dir, mode_);
  }
}

}  // namespace web0
