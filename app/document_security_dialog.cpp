#include "document_security_dialog.h"

#include "design/components.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QVBoxLayout>
#include <algorithm>

namespace onpdf::app {
namespace {

QLineEdit* password_field(QWidget* parent, const char* name) {
  auto* field = new QLineEdit(parent);
  field->setObjectName(QString::fromLatin1(name));
  field->setEchoMode(QLineEdit::Password);
  return field;
}

QCheckBox* check(QWidget* parent, const QString& text, const char* name, bool on) {
  auto* box = new QCheckBox(text, parent);
  box->setObjectName(QString::fromLatin1(name));
  box->setChecked(on);
  return box;
}

std::string utf8(const QLineEdit* field) {
  // macOS 입력기는 한글을 NFD 로 줄 수 있다 — 다른 기기에서 같은 암호로 열리도록 NFC 로
  return field->text().normalized(QString::NormalizationForm_C).toStdString();
}

}  // namespace

DocumentSecurityDialog::DocumentSecurityDialog(const Initial& initial, QWidget* parent)
    : QDialog(parent) {
  setObjectName(QStringLiteral("document_security"));
  setWindowTitle(tr("Document Security"));
  auto* layout = new QVBoxLayout(this);

  auto* intro = new QLabel(
      tr("Passwords and permissions are applied when you save (AES-256 encryption)."), this);
  intro->setWordWrap(true);
  layout->addWidget(intro);

  auto* open_group = new QGroupBox(this);
  auto* open_form = new QFormLayout(open_group);
  open_required_ = check(open_group, tr("Require a password to open the document"), "open_required",
                         initial.open_required);
  user_password_ = password_field(open_group, "user_password");
  user_confirm_ = password_field(open_group, "user_confirm");
  open_form->addRow(open_required_);
  open_form->addRow(tr("Open password:"), user_password_);
  open_form->addRow(tr("Confirm:"), user_confirm_);
  layout->addWidget(open_group);

  auto* perm_group = new QGroupBox(this);
  auto* perm_form = new QFormLayout(perm_group);
  restrict_ =
      check(perm_group, tr("Restrict printing and editing"), "restrict", initial.restricted);
  owner_password_ = password_field(perm_group, "owner_password");
  owner_confirm_ = password_field(perm_group, "owner_confirm");
  print_ = new QComboBox(perm_group);
  print_->setObjectName(QStringLiteral("print_permission"));
  print_->addItem(tr("High resolution"), static_cast<int>(engine::PrintPermission::kFull));
  print_->addItem(tr("Low resolution"), static_cast<int>(engine::PrintPermission::kLowResolution));
  print_->addItem(tr("Not allowed"), static_cast<int>(engine::PrintPermission::kNone));
  print_->setCurrentIndex(print_->findData(static_cast<int>(initial.permissions.print)));
  const auto& p = initial.permissions;
  copy_ = check(perm_group, tr("Copy text and images"), "allow_copy", p.copy);
  modify_ = check(perm_group, tr("Edit content"), "allow_modify", p.modify);
  annotate_ = check(perm_group, tr("Add comments"), "allow_annotate", p.annotate);
  fill_forms_ = check(perm_group, tr("Fill in forms"), "allow_forms", p.fill_forms);
  assemble_ =
      check(perm_group, tr("Insert, delete and rotate pages"), "allow_assemble", p.assemble);
  perm_form->addRow(restrict_);
  perm_form->addRow(tr("Permissions password:"), owner_password_);
  perm_form->addRow(tr("Confirm:"), owner_confirm_);
  perm_form->addRow(tr("Printing:"), print_);
  for (QCheckBox* box : {copy_, modify_, annotate_, fill_forms_, assemble_}) perm_form->addRow(box);
  layout->addWidget(perm_group);

  auto* warning = new QLabel(
      tr("If you forget the open password, the document cannot be opened. OnPdf cannot recover "
         "it."),
      this);
  warning->setWordWrap(true);
  layout->addWidget(warning);

  ascii_warning_ = new QLabel(
      tr("A password with characters outside ASCII (such as Korean) cannot be entered in macOS "
         "Preview or Safari, so the document will not open there. Adobe Reader, Chrome and OnPdf "
         "can open it."),
      this);
  ascii_warning_->setObjectName(QStringLiteral("security_ascii_warning"));
  ascii_warning_->setWordWrap(true);
  design::style_notice_banner(*ascii_warning_);
  ascii_warning_->hide();
  layout->addWidget(ascii_warning_);

  error_ = new QLabel(this);
  error_->setObjectName(QStringLiteral("security_error"));
  error_->setWordWrap(true);
  design::style_notice_banner(*error_);  // 디자인 시스템 안내 띠 (색 하드코딩 금지)
  error_->hide();
  layout->addWidget(error_);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  connect(buttons, &QDialogButtonBox::accepted, this, &DocumentSecurityDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  layout->addWidget(buttons);

  connect(open_required_, &QCheckBox::toggled, this, &DocumentSecurityDialog::update_enabled);
  connect(restrict_, &QCheckBox::toggled, this, &DocumentSecurityDialog::update_enabled);
  for (QCheckBox* box : {open_required_, restrict_})
    connect(box, &QCheckBox::toggled, this, &DocumentSecurityDialog::update_ascii_warning);
  for (QLineEdit* field : {user_password_, owner_password_})
    connect(field, &QLineEdit::textChanged, this, &DocumentSecurityDialog::update_ascii_warning);
  // 고치기 시작하면 강조·안내를 지운다 (#197)
  for (QLineEdit* field : {user_password_, user_confirm_, owner_password_, owner_confirm_})
    connect(field, &QLineEdit::textEdited, this, &DocumentSecurityDialog::clear_error);
  for (QCheckBox* box : {open_required_, restrict_})
    connect(box, &QCheckBox::toggled, this, &DocumentSecurityDialog::clear_error);
  update_enabled();
  update_ascii_warning();
}

void DocumentSecurityDialog::update_enabled() {
  const bool open = open_required_->isChecked();
  user_password_->setEnabled(open);
  user_confirm_->setEnabled(open);
  const bool restricted = restrict_->isChecked();
  for (QWidget* w : std::initializer_list<QWidget*>{owner_password_, owner_confirm_, print_, copy_,
                                                    modify_, annotate_, fill_forms_, assemble_})
    w->setEnabled(restricted);
}

void DocumentSecurityDialog::update_ascii_warning() {
  const auto non_ascii = [](const QString& text) {
    return std::any_of(text.begin(), text.end(), [](QChar c) { return c.unicode() >= 0x80; });
  };
  const bool show = (open_required_->isChecked() && non_ascii(user_password_->text())) ||
                    (restrict_->isChecked() && non_ascii(owner_password_->text()));
  ascii_warning_->setVisible(show);
}

DocumentSecurityDialog::Problem DocumentSecurityDialog::find_problem() const {
  const bool open = open_required_->isChecked();
  const bool restricted = restrict_->isChecked();
  if (open) {
    if (user_password_->text().isEmpty()) return {tr("Enter an open password."), user_password_};
    if (user_password_->text() != user_confirm_->text())
      return {tr("The open passwords do not match."), user_confirm_};
  }
  if (restricted) {
    if (owner_password_->text().isEmpty())
      return {tr("Enter a permissions password."), owner_password_};
    if (owner_password_->text() != owner_confirm_->text())
      return {tr("The permissions passwords do not match."), owner_confirm_};
    if (open && owner_password_->text() == user_password_->text())
      return {tr("The permissions password must be different from the open password."),
              owner_password_};
  }
  if (open && utf8(user_password_).size() > engine::kMaxPasswordBytes)
    return {tr("The password is too long."), user_password_};
  if (restricted && utf8(owner_password_).size() > engine::kMaxPasswordBytes)
    return {tr("The password is too long."), owner_password_};
  return {};
}

QString DocumentSecurityDialog::problem() const {
  return find_problem().reason;
}

void DocumentSecurityDialog::clear_error() {
  if (error_field_ != nullptr) design::set_field_state(*error_field_, design::FieldState::kNormal);
  error_field_ = nullptr;
  error_->hide();
}

engine::DocumentSecurity DocumentSecurityDialog::security() const {
  engine::DocumentSecurity s;
  if (open_required_->isChecked()) s.user_password = utf8(user_password_);
  if (restrict_->isChecked()) {
    s.owner_password = utf8(owner_password_);
    s.permissions.print = static_cast<engine::PrintPermission>(print_->currentData().toInt());
    s.permissions.copy = copy_->isChecked();
    s.permissions.modify = modify_->isChecked();
    s.permissions.annotate = annotate_->isChecked();
    s.permissions.fill_forms = fill_forms_->isChecked();
    s.permissions.assemble = assemble_->isChecked();
  }
  return s;
}

void DocumentSecurityDialog::accept() {
  const Problem problem = find_problem();
  if (problem.reason.isEmpty()) {
    QDialog::accept();
    return;
  }
  clear_error();
  error_->setText(problem.reason);
  error_->show();
  if (problem.field != nullptr) {  // 문제 칸을 디자인 시스템 오류 상태로 강조하고 그리로 (#197)
    error_field_ = problem.field;
    design::set_field_state(*error_field_, design::FieldState::kError);
    error_field_->setFocus();
    error_field_->selectAll();
  }
}

}  // namespace onpdf::app
