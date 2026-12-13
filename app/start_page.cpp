#include "start_page.h"

#include "design/platform.h"
#include "design/theme.h"
#include "design/tokens.h"
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QShortcut>
#include <QVBoxLayout>

namespace onpdf::app {

StartPage::StartPage(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("start_page"));
  // 가운데 열 (최대 폭 560): 제목 · 안내 · 버튼 · 최근 문서 · 끌어 놓기 안내
  auto* outer = new QHBoxLayout(this);
  outer->addStretch(1);
  auto* column = new QVBoxLayout;
  column->setSpacing(design::space::kM);
  outer->addLayout(column, 3);
  outer->addStretch(1);

  column->addStretch(1);
  auto* title = new QLabel(QStringLiteral("OnPdf"), this);
  title->setFont(design::font(design::TextRole::kTitle, font()));
  column->addWidget(title);
  auto* subtitle = new QLabel(tr("Open a PDF to read, annotate and edit it."), this);
  subtitle->setWordWrap(true);
  column->addWidget(subtitle);

  auto* buttons = new QHBoxLayout;
  buttons->setSpacing(design::space::kS);
  open_button_ = new QPushButton(tr("Open File..."), this);
  open_button_->setObjectName(QStringLiteral("start_open"));
  open_button_->setDefault(true);
  open_button_->setToolTip(design::shortcut_text(QKeySequence(QKeySequence::Open)));
  merge_button_ = new QPushButton(tr("Merge PDFs..."), this);
  merge_button_->setObjectName(QStringLiteral("start_merge"));
  buttons->addWidget(open_button_);
  buttons->addWidget(merge_button_);
  buttons->addStretch(1);
  column->addLayout(buttons);
  column->addSpacing(design::space::kL);

  auto* recent_title = new QLabel(tr("Recent"), this);
  recent_title->setFont(design::font(design::TextRole::kBodyStrong, font()));
  column->addWidget(recent_title);
  recent_list_ = new QListWidget(this);
  recent_list_->setObjectName(QStringLiteral("start_recent"));
  recent_list_->setUniformItemSizes(true);
  column->addWidget(recent_list_, 4);
  empty_label_ = new QLabel(tr("No recent files"), this);
  empty_label_->setObjectName(QStringLiteral("start_recent_empty"));
  column->addWidget(empty_label_);

  auto* drop_hint = new QLabel(tr("You can also drop a PDF anywhere in this window."), this);
  drop_hint->setFont(design::font(design::TextRole::kCaption, font()));
  drop_hint->setWordWrap(true);
  column->addWidget(drop_hint);
  column->addStretch(1);

  connect(open_button_, &QPushButton::clicked, this, &StartPage::open_requested);
  connect(merge_button_, &QPushButton::clicked, this, &StartPage::merge_requested);
  // 시작 화면 관례대로 한 번 누르기로 연다. 키보드는 Enter. (activated 는 두 번 누르기에서 한 번
  // 누르기와 겹쳐 같은 파일을 두 번 열므로 쓰지 않는다)
  connect(recent_list_, &QListWidget::itemClicked, this, &StartPage::activate);
  for (const QKeySequence& key : {QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)}) {
    auto* enter = new QShortcut(key, recent_list_);
    enter->setContext(Qt::WidgetShortcut);
    connect(enter, &QShortcut::activated, this, [this] { activate(recent_list_->currentItem()); });
  }
  set_recent({});
}

void StartPage::set_recent(const QStringList& paths) {
  recent_list_->clear();
  for (const QString& path : paths) {
    const QFileInfo info(path);
    auto* item =
        new QListWidgetItem(QStringLiteral("%1\n%2").arg(
                                info.fileName(), QDir::toNativeSeparators(info.absolutePath())),
                            recent_list_);
    item->setData(Qt::UserRole, path);
    item->setToolTip(QDir::toNativeSeparators(path));
  }
  recent_list_->setVisible(!paths.isEmpty());
  empty_label_->setVisible(paths.isEmpty());
}

void StartPage::set_merge_enabled(bool enabled) {
  merge_button_->setEnabled(enabled);
}

void StartPage::activate(QListWidgetItem* item) {
  if (item == nullptr) return;
  emit recent_requested(item->data(Qt::UserRole).toString());
}

}  // namespace onpdf::app
