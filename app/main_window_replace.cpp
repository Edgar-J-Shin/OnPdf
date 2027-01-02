// MainWindow 의 찾아 바꾸기 (#467): 검색 결과 → 워커에서 계획 → (모두 바꾸기면 미리보기) → 실행

#include "onpdf/core/platform/path.h"
#include "onpdf/edit/replace_matches.h"

#include "design/components.h"
#include "document_view.h"
#include "edit_controller.h"
#include "main_window.h"
#include "replace_preview_dialog.h"
#include "search_panel.h"
#include "ui_dispatcher.h"
#include <QPointer>
#include <QStatusBar>
#include <algorithm>
#include <tuple>

namespace onpdf::app {

void MainWindow::open_replace() {
  open_find();
  search_panel_->show_replace(true);
}

// 워커에서 쓰는 글꼴 고르기: fallback_font_for 와 같은 규칙, 글꼴 캐시는 이 작업 것
edit::FaceProvider MainWindow::replace_faces() const {
  struct Cache {
    std::vector<std::pair<std::string, std::shared_ptr<const edit::FontFace>>> faces;
  };
  const bool allow_cff = session_->handle().info().signature_count == 0;
  return [catalog = font_catalog_, bundled = text_font_, allow_cff,
          cache = std::make_shared<Cache>()](const std::string& name, FontStyle style,
                                             const std::string& utf8) {
    const auto load = [&](const edit::FontEntry& entry) -> std::shared_ptr<const edit::FontFace> {
      const std::string key =
          onpdf::path_to_utf8(entry.path) + "#" + std::to_string(entry.face_index);
      for (const auto& [k, face] : cache->faces)
        if (k == key) return face;
      auto loaded = edit::FontFace::load(entry.path, entry.face_index);
      cache->faces.emplace_back(key, loaded ? *loaded : nullptr);
      return cache->faces.back().second;
    };
    edit::FaceChoice out;
    out.face = choose_fallback_font(catalog.get(), bundled, allow_cff, name, utf8, style, load,
                                    &out.same_family);
    return out;
  };
}

bool MainWindow::replace_ready() {
  if (!session_->has_document() || !tab_->search || tab_->replace_planning) return false;
  if (!session_->handle().info().permissions.modify_contents) {
    show_transient(tr("This document does not allow content changes"));
    return false;
  }
  if (session_->handle().info().signature_count > 0) {
    show_transient(tr("Text in a signed document cannot be edited"));
    return false;
  }
  if (text_font_ == nullptr) {
    show_transient(tr("The bundled font is missing, so text cannot be added"));
    return false;
  }
  if (!text_edits_allowed_) return false;  // 다른 편집·저장 중
  if (!tab_->search->active() ||
      tab_->search->query() !=
          view::normalize_query(search_panel_->query().toUtf8().toStdString())) {
    on_search_query(search_panel_->query(), search_panel_->options());  // 먼저 찾는다
    return false;
  }
  if (tab_->search->total() == 0) return false;
  return fonts_ready({});
}

void MainWindow::on_replace_requested() {
  if (!replace_ready()) return;
  const auto hit = tab_->search->current();
  if (!hit) return;
  const auto* hits = tab_->search->hits_on(hit->page);
  const auto* rects = tab_->search->rects_on(hit->page);
  if (hits == nullptr || rects == nullptr) return;
  const auto index =
      static_cast<std::size_t>(std::find(hits->begin(), hits->end(), hit->range) - hits->begin());
  if (index >= rects->size()) return;
  edit::ReplaceRequest request;
  request.pages.push_back({hit->page, *rects});
  request.only = index;
  plan_replace(std::move(request));
}

void MainWindow::on_replace_all_requested() {
  if (!replace_ready()) return;
  if (tab_->search->searching()) {
    show_transient(tr("Still searching. Try again when the search is done"));
    return;
  }
  edit::ReplaceRequest request;
  for (const int page : tab_->search->pages_with_hits())
    if (const auto* rects = tab_->search->rects_on(page)) request.pages.push_back({page, *rects});
  plan_replace(std::move(request));
}

void MainWindow::plan_replace(edit::ReplaceRequest request) {
  request.query = tab_->search->query();
  request.replacement =
      search_panel_->replacement().normalized(QString::NormalizationForm_C).toUtf8().toStdString();
  request.options = {tab_->search->options().match_case, tab_->search->options().whole_word};
  tab_->replace_planning = true;
  update_replace_state();
  auto plan = std::make_shared<onpdf::Result<edit::ReplacePlan>>();
  const auto faces = replace_faces();
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<MainWindow> self(this);
  const std::uint64_t document = tab_->document_generation;
  const TabId id = tab_->id;
  const auto last = edit_->undo_command();
  session_->handle().modify(
      // 문서는 바꾸지 않는다 (계획만)
      [plan, faces, request](engine::EditableDocument& doc) -> onpdf::Result<engine::ChangeSet> {
        *plan = edit::plan_replacements(doc, request, faces);
        return engine::ChangeSet{};
      },
      [dispatcher, self, plan, faces, request, document, id,
       last](onpdf::Result<engine::ChangeSet> r) {
        const bool ran = r.has_value();
        dispatcher->post_to(self, [plan, faces, request, document, id, last, ran](MainWindow* w) {
          Tab* tab = w->find_tab(id);
          if (tab == nullptr) return;  // 닫은 탭 (#483)
          tab->replace_planning = false;
          // 다른 탭을 보고 있으면 버린다 — 바꾸기는 보이는 검색 결과에만 한다
          if (tab != w->tab_) return;
          w->update_replace_state();
          if (!ran || document != w->tab_->document_generation) return;
          // 그 사이 다른 편집이 있었으면 계획이 맞지 않는다
          if (w->edit_->busy() || w->edit_->undo_command() != last) return;
          if (!*plan) {
            w->show_transient(tr("The text could not be replaced"));
            return;
          }
          w->run_replace(std::move(**plan), faces, request);
        });
      });
}

void MainWindow::run_replace(edit::ReplacePlan plan, edit::FaceProvider faces,
                             const edit::ReplaceRequest& request) {
  const bool all = !request.only;
  if (all) {
    ReplacePreviewDialog dialog(plan, QString::fromStdString(request.query),
                                QString::fromStdString(request.replacement), this);
    if (dialog.exec() != QDialog::Accepted) return;
  } else if (plan.items.empty()) {
    show_transient(tr("Not replaced: %1").arg(ReplacePreviewDialog::skipped_summary(plan.skipped)));
    on_find_next();
    return;
  }
  if (!text_edits_allowed_) return;
  tab_->text_replace = TextReplace{};
  tab_->text_replace->all = all;
  for (const auto& item : plan.items) {
    if (item.substituted.empty()) continue;
    tab_->text_replace->substitute = QString::fromStdString(item.substitute_family);
  }
  if (!all) {
    const auto& page = request.pages.front();
    const edit::MatchOptions options = request.options;
    tab_->replace_next = ReplaceNext{page.page, page.hits[*request.only].front(),
                                edit::find_matches(edit::decode_utf8(request.replacement),
                                                   edit::decode_utf8(request.query), options)
                                    .size()};
  }
  auto command = std::make_shared<edit::ReplaceMatchesCommand>(std::move(plan), std::move(faces));
  tab_->text_replace->command = command;
  tab_->text_replace->stop = std::make_shared<std::atomic_bool>(false);
  command->set_stop_flag(tab_->text_replace->stop);
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<MainWindow> self(this);
  command->set_progress([dispatcher, self](int done, int total) {  // 워커
    if (total < 2) return;
    dispatcher->post_to(self, [done, total](MainWindow* w) {
      if (!w->tab_->text_replace) return;  // 끝났다
      w->statusBar()->showMessage(tr("Replacing… %1/%2").arg(done).arg(total));
      w->selection_status_shown_ = false;
    });
  });
  if (!edit_->run(command)) {
    tab_->text_replace.reset();
    tab_->replace_next.reset();
  }
  update_replace_state();
}

void MainWindow::stop_replace() {
  if (tab_->text_replace && tab_->text_replace->stop) tab_->text_replace->stop->store(true);
}

// 성공·실패 공용. 끝난 바꾸기의 결과를 알린다
bool MainWindow::announce_replace(bool failed) {
  if (!tab_->text_replace || edit_->busy()) return false;
  const TextReplace done = std::move(*tab_->text_replace);
  tab_->text_replace.reset();
  update_replace_state();
  const QString left = ReplacePreviewDialog::skipped_summary(done.command->skipped());
  if (failed || edit_->undo_command() != done.command) {
    tab_->replace_next.reset();
    show_transient(left.isEmpty() ? tr("The text could not be replaced")
                                  : tr("Not replaced: %1").arg(left));
    return true;
  }
  QString text = tr("Replaced %n place(s)", nullptr, done.command->replaced());
  if (done.command->stopped()) text += QStringLiteral(" · ") + tr("stopped");
  if (!left.isEmpty()) text += QStringLiteral(" · ") + tr("Left as is — %1").arg(left);
  if (!done.all && !done.substitute.isEmpty())
    text += QStringLiteral(" · ") + tr("used the font %1").arg(done.substitute);
  statusBar()->showMessage(text, 10000);
  selection_status_shown_ = false;
  return true;
}

// 하나 바꾼 뒤 다시 찾은 결과에서 그다음 것을 고른다. 바꾼 글이 쪽 내용의 끝으로 가 검색 순서가
// 달라지므로 자리(위 → 아래, 왼쪽 → 오른쪽)로 찾는다
void MainWindow::select_after_replace() {
  if (!tab_->replace_next || edit_->busy() || !tab_->search || !tab_->search->active() ||
      tab_->search->searching())
    return;
  const ReplaceNext next = *tab_->replace_next;
  tab_->replace_next.reset();
  if (tab_->search->total() == 0) return;
  if (const auto* rects = tab_->search->rects_on(next.page); rects != nullptr) {
    std::vector<std::tuple<double, double, std::size_t>> after;
    const double line = next.at.y + next.at.h / 2;
    for (std::size_t k = 0; k < rects->size(); ++k) {
      if ((*rects)[k].empty()) continue;
      const onpdf::Rect& r = (*rects)[k].front();
      const double middle = r.y + r.h / 2;
      const bool same_line = std::abs(middle - line) < next.at.h / 2;
      if (same_line ? r.x >= next.at.x - 1.0 : middle > line)
        after.emplace_back(same_line ? line : middle, r.x, k);
    }
    std::sort(after.begin(), after.end());
    if (next.inner < after.size()) {
      tab_->search->select(next.page, std::get<2>(after[next.inner]));
      return;
    }
  }
  const std::vector<int> pages = tab_->search->pages_with_hits();
  const auto it = std::upper_bound(pages.begin(), pages.end(), next.page);
  tab_->search->select(it != pages.end() ? *it : pages.front(), 0);
}

void MainWindow::update_replace_state() {
  const bool running = tab_->text_replace && tab_->text_replace->all;
  const bool found = tab_->search && tab_->search->active() && tab_->search->total() > 0;
  search_panel_->set_replace_state(
      found && text_edits_allowed_ && !tab_->replace_planning,
      found && text_edits_allowed_ && !tab_->replace_planning && !tab_->search->searching(),
      running);
}

}  // namespace onpdf::app
