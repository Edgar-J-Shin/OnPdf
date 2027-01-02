// MainWindow 의 "쪽을 이미지로 내보내기" (#385): 대화상자 → 파일·폴더 고르기 → PageImageJob → 결과.
// 내보내는 동안은 인쇄와 같이 편집을 막는다 (쪽 번호·크기가 바뀌지 않게)

#include "onpdf/core/platform/path.h"

#include "document_view.h"
#include "edit_controller.h"
#include "main_window.h"
#include "page_image_dialog.h"
#include "page_image_job.h"
#include "settings.h"
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QUrl>
#include <algorithm>

namespace onpdf::app {

namespace {

// "1, 2, 5" (길면 앞 10쪽과 …)
QString page_list(const std::vector<int>& pages) {
  constexpr std::size_t kShown = 10;
  QStringList out;
  for (std::size_t i = 0; i < std::min(pages.size(), kShown); ++i)
    out << QString::number(pages[i] + 1);
  return out.join(QStringLiteral(", ")) +
         (pages.size() > kShown ? QStringLiteral(", …") : QString());
}

}  // namespace

bool MainWindow::exporting_page_images() const noexcept {
  return tab_->page_image_job && tab_->page_image_job->active();
}

void MainWindow::on_export_page_images() {
  if (!export_pages_action_->isEnabled() || !session_->has_document()) return;
  const engine::DocumentInfo info = session_->handle().info();
  const PageImageDialog::Context context{info.page_sizes, std::max(0, view_->current_page()),
                                         target_pages(), !view_->redaction_marks().empty()};
  const std::uint64_t document = tab_->document_generation;
  PageImageDialog dialog(context, settings_->page_image_options(), this);
  if (dialog.exec() != QDialog::Accepted) return;
  const std::vector<int> pages = dialog.pages();
  const PageImageOptions options = dialog.options();
  if (pages.empty()) return;
  settings_->set_page_image_options(options);

  const QFileInfo source(session_->path());
  const QString start = start_dir(DirKind::kImage, source.absolutePath());
  const QString suffix = page_image_suffix(options.format);
  QStringList paths;
  bool ask_overwrite = false;
  if (pages.size() == 1) {
    QString path = QFileDialog::getSaveFileName(
        this, tr("Export Page as Image"),
        QDir(start).filePath(page_image_name(source.completeBaseName(), pages.front(),
                                             info.page_count, options.format)),
        options.format == PageImageFormat::kJpeg ? tr("JPEG images (*.jpg *.jpeg)")
                                                 : tr("PNG images (*.png)"));
    if (path.isEmpty()) return;
    const QString typed = QFileInfo(path).suffix().toLower();
    if (typed != suffix && !(suffix == QLatin1String("jpg") && typed == QLatin1String("jpeg"))) {
      path += QLatin1Char('.') + suffix;
      ask_overwrite = true;  // 파일 창은 바뀐 이름을 묻지 않았다
    }
    remember_dir(DirKind::kImage, path);
    paths << path;
  } else {
    const QString dir =
        QFileDialog::getExistingDirectory(this, tr("Folder for the page images"), start);
    if (dir.isEmpty()) return;
    remember_dir(DirKind::kImage, dir);
    for (int page : pages)
      paths << QDir(dir).filePath(
          page_image_name(source.completeBaseName(), page, info.page_count, options.format));
    ask_overwrite = true;
  }
  if (document != tab_->document_generation) return;  // 창이 떠 있는 사이 다른 문서를 열었다
  if (ask_overwrite && !confirm_page_image_overwrite(paths)) return;
  export_page_images(pages, options, paths);
}

bool MainWindow::confirm_page_image_overwrite(const QStringList& paths) {
  const auto existing =
      std::ranges::count_if(paths, [](const QString& p) { return QFileInfo::exists(p); });
  if (existing == 0) return true;
  QMessageBox box(QMessageBox::Question, tr("Export Pages as Images"),
                  tr("%n file(s) with the same name will be overwritten. Continue?", nullptr,
                     static_cast<int>(existing)),
                  QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("page_images_overwrite"));
  QPushButton* go = box.addButton(tr("Overwrite"), QMessageBox::AcceptRole);
  box.setDefaultButton(box.addButton(tr("Cancel"), QMessageBox::RejectRole));
  box.exec();
  return box.clickedButton() == go;
}

bool MainWindow::export_page_images(const std::vector<int>& pages, const PageImageOptions& options,
                                    const QStringList& paths) {
  if (!session_->has_document() || !session_->handle().valid() || exporting_page_images())
    return false;
  if (pages.empty() || pages.size() != static_cast<std::size_t>(paths.size())) return false;
  const engine::DocumentInfo info = session_->handle().info();
  if (!info.permissions.extract) {
    show_transient(tr("This document does not allow copying its content"));
    return false;
  }
  if (!settle_form_edits()) return false;  // 입력 중인 칸 값까지 내보낸다 (#51)
  if (edit_->busy()) {
    show_transient(tr("Applying edits. Try exporting again in a moment"));
    return false;
  }
  std::vector<PageImageJob::Item> items;
  for (std::size_t i = 0; i < pages.size(); ++i) {
    const int page = pages[i];
    if (page < 0 || static_cast<std::size_t>(page) >= info.page_sizes.size()) return false;
    items.push_back(
        {page, info.page_sizes[static_cast<std::size_t>(page)], paths[static_cast<qsizetype>(i)]});
  }
  tab_->page_image_job =
      std::make_unique<PageImageJob>(session_->handle(), dispatcher_, std::move(items), options);
  PageImageJob* job = tab_->page_image_job.get();
  delete tab_->page_image_progress;
  tab_->page_image_progress =
      new QProgressDialog(tr("Exporting pages…"), tr("Cancel"), 0, job->total(), this);
  tab_->page_image_progress->setObjectName(QStringLiteral("page_images_progress"));
  tab_->page_image_progress->setWindowTitle(tr("Export Pages as Images"));
  tab_->page_image_progress->setWindowModality(Qt::NonModal);  // 인쇄와 같은 이유 (print_with)
  tab_->page_image_progress->setMinimumDuration(300);
  tab_->page_image_progress->setAutoClose(false);
  tab_->page_image_progress->setAutoReset(false);
  tab_->page_image_progress->setValue(0);
  QProgressDialog* progress = tab_->page_image_progress;
  connect(
      job, &PageImageJob::progress, progress,
      [progress](int done, int) { progress->setValue(done); }, Qt::QueuedConnection);
  connect(progress, &QProgressDialog::canceled, job, [job] { job->cancel(); });
  // 다음 이벤트 턴에: 결과 창을 닫기 전에 다른 문서를 열면 작업 객체가 사라진다
  const TabId id = tab_->id;  // 다른 탭을 보는 동안 끝날 수 있다 (#483)
  connect(
      job, &PageImageJob::finished, this, [this, id] { on_page_images_finished(id); },
      Qt::QueuedConnection);
  job->start();
  update_edit_actions();
  return true;
}

void MainWindow::close_page_image_progress() {
  if (tab_->page_image_progress == nullptr) return;
  tab_->page_image_progress->hide();
  tab_->page_image_progress->deleteLater();
  tab_->page_image_progress = nullptr;
}

void MainWindow::discard_page_image_job() {
  if (!tab_->page_image_job) return;
  tab_->page_image_job.reset();
  close_page_image_progress();
}

bool MainWindow::confirm_cancel_page_images_for(const QString& path, bool closing) {
  const QString name = QFileInfo(path).fileName();
  QMessageBox box(
      QMessageBox::Question, tr("Export Pages as Images"),
      closing ? tr("Pages of %1 are being exported as images. Cancel the export and close it?")
                    .arg(name)
              : tr("Pages are being exported as images. Cancel the export and open %1?").arg(name),
      QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("page_images_busy_question"));
  const QString verb = closing ? tr("Cancel Export and Close") : tr("Cancel Export and Open");
  QPushButton* go = box.addButton(verb, QMessageBox::AcceptRole);
  box.setDefaultButton(box.addButton(tr("Keep Exporting"), QMessageBox::RejectRole));
  box.exec();
  if (box.clickedButton() != go) return false;
  if (tab_->page_image_job) tab_->page_image_job->cancel();
  return true;
}

void MainWindow::on_page_images_finished(TabId id) {
  Tab* found = find_tab(id);
  if (found == nullptr) return;  // 닫은 탭 (작업도 함께 사라졌다)
  Tab& tab = *found;
  if (!tab.page_image_job || tab.page_image_job->active()) return;  // 그새 버렸거나 다시 시작했다
  if (tab.page_image_progress != nullptr) {
    tab.page_image_progress->hide();
    tab.page_image_progress->deleteLater();
    tab.page_image_progress = nullptr;
  }
  if (&tab == tab_) update_edit_actions();
  const PageImageJob::Report report = tab.page_image_job->report();
  const int total = tab.page_image_job->total();
  tab.page_image_job.reset();
  // 결과는 그 탭을 볼 때 알린다
  run_for_tab(tab, [this, report, total] { show_page_images_report(report, total); });
}

void MainWindow::show_page_images_report(const PageImageJob::Report& report, int total) {
  const auto written = static_cast<int>(report.written.size());
  if (report.cancelled) {
    show_transient(written == 0
                       ? tr("Export cancelled")
                       : tr("Export cancelled. %n file(s) were already saved", nullptr, written));
    return;
  }
  QStringList notes;
  if (!report.write_error.isEmpty())
    notes << tr("Cannot save the image: %1").arg(report.write_error);
  if (!report.failed.empty())
    notes << tr("These pages could not be drawn: %1").arg(page_list(report.failed));
  if (!report.reduced.empty())
    notes << tr("These pages are very large and were saved at a lower resolution: %1")
                 .arg(page_list(report.reduced));
  if (total == 1 && notes.isEmpty()) {
    show_transient(tr("Saved the image: %1").arg(QFileInfo(report.written.front()).fileName()));
    return;
  }
  const bool problem = !report.write_error.isEmpty() || !report.failed.empty();
  QMessageBox box(problem ? QMessageBox::Warning : QMessageBox::Information,
                  tr("Export Pages as Images"), tr("Saved %n file(s).", nullptr, written),
                  QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("page_images_done"));
  box.setInformativeText(notes.join(QLatin1Char('\n')));
  QPushButton* open_folder =
      written > 0 ? box.addButton(tr("Open Folder"), QMessageBox::ActionRole) : nullptr;
  box.setDefaultButton(box.addButton(tr("OK"), QMessageBox::AcceptRole));
  box.exec();
  if (open_folder != nullptr && box.clickedButton() == open_folder)
    QDesktopServices::openUrl(
        QUrl::fromLocalFile(QFileInfo(report.written.front()).absolutePath()));
}

}  // namespace onpdf::app
