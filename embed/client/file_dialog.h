#ifndef WEB0_CLIENT_FILE_DIALOG_H_
#define WEB0_CLIENT_FILE_DIALOG_H_

#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "content/public/browser/file_select_listener.h"
#include "third_party/blink/public/mojom/choosers/file_chooser.mojom.h"
#include "ui/shell_dialogs/select_file_dialog.h"

namespace content {
class RenderFrameHost;
}  // namespace content

namespace web0 {

// What a page asked of the file chooser, in a line for the log: a test has no
// hand on the panel, and the feature off says why nothing comes up.
std::string FileChooserLine(const blink::mojom::FileChooserParams& params);

// The file dialogs of the process go through the client from here on: the
// ones //content opens itself, for the File System Access API, come past the
// entry of the window. Call once, before the first page.
void InstallFileDialog();

// The request of a page for files, answered by the system dialog: one for a
// request. It ends once, whichever way the dialog went, and the page hears of
// it. The window of the page keeps it.
class FileDialog final : public base::RefCountedThreadSafe<FileDialog>,
                         public ui::SelectFileDialog::Listener {
 public:
  // A request yet to ask.
  static scoped_refptr<FileDialog> Make();

  // Tells the page that its request ended without a file: the feature is
  // off, or the page asked for what the client does not choose.
  static void Decline(scoped_refptr<content::FileSelectListener> listener);

  // Asks the user for the files of `params` on the window of the page of
  // `frame`.
  void Ask(content::RenderFrameHost* frame,
           scoped_refptr<content::FileSelectListener> listener,
           const blink::mojom::FileChooserParams& params);

  // Ends the request as cancelled, from outside the panel: its window is
  // going, or the page asked for files again. The panel goes with it.
  void Cancel();

 private:
  friend class base::RefCountedThreadSafe<FileDialog>;
  FileDialog();
  ~FileDialog() override;

  // ui::SelectFileDialog::Listener:
  void FileSelected(const ui::SelectedFileInfo& file, int index) override;
  void MultiFilesSelected(
      const std::vector<ui::SelectedFileInfo>& file_li) override;
  void FileSelectionCanceled() override;

  // Ends the request with the files of `file_li`, which are the ones under
  // `base_dir`, down to the last one.
  void TakeDir(const base::FilePath& base_dir,
               std::vector<blink::mojom::FileChooserFileInfoPtr> file_li);

  // Ends the request: cancelled where `file_li` is empty.
  void Done(std::vector<blink::mojom::FileChooserFileInfoPtr> file_li,
            const base::FilePath& base_dir);

  scoped_refptr<content::FileSelectListener> listener_;
  blink::mojom::FileChooserParams::Mode mode_ =
      blink::mojom::FileChooserParams::Mode::kOpen;
  scoped_refptr<ui::SelectFileDialog> dialog_;
  // The request has ended.
  bool done_ = false;
};

}  // namespace web0

#endif  // WEB0_CLIENT_FILE_DIALOG_H_
