#include "recovery_store.h"

#include "settings.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <algorithm>

namespace onpdf::app::recovery {

namespace {

constexpr auto kOwnerOnly =
    QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;

QString dir_for(const QString& original) {
  const QByteArray key =
      QCryptographicHash::hash(original.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
  return QDir(root()).filePath(QString::fromLatin1(key));
}

QString document_in(const QString& dir) {
  return QDir(dir).filePath(QStringLiteral("document.pdf"));
}

QString info_in(const QString& dir) {
  return QDir(dir).filePath(QStringLiteral("info.ini"));
}

// 폴더 밖에 둔다 — 폴더를 통째로 지울 때 잠금 파일이 걸리지 않게
std::unique_ptr<QLockFile> make_lock(const QString& dir) {
  auto lock = std::make_unique<QLockFile>(dir + QStringLiteral(".lock"));
  lock->setStaleLockTime(0);  // 오래 열어 둔 문서도 잠금이 유효하다. 죽은 프로세스의 것은 풀린다
  return lock;
}

}  // namespace

bool Entry::original_changed() const {
  const QFileInfo info(original);
  if (!info.exists()) return original_size >= 0;
  return info.size() != original_size ||
         info.lastModified().toMSecsSinceEpoch() != original_mtime_ms;
}

QString root() {
  const QString settings = Settings::default_path();
  if (!settings.isEmpty()) return QFileInfo(settings).dir().filePath(QStringLiteral("recovery"));
  return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
      .filePath(QStringLiteral("recovery"));
}

std::vector<Entry> pending() {
  std::vector<Entry> entries;
  const QFileInfoList dirs = QDir(root()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
  for (const QFileInfo& dir : dirs) {
    const QString path = dir.absoluteFilePath();
    const auto lock = make_lock(path);
    if (!lock->tryLock(0)) continue;  // 다른 OnPdf 가 편집 중이다
    const QSettings info(info_in(path), QSettings::IniFormat);
    Entry entry;
    entry.original = info.value(QStringLiteral("original")).toString();
    entry.file = document_in(path);
    entry.saved_at =
        QDateTime::fromString(info.value(QStringLiteral("saved_at")).toString(), Qt::ISODateWithMs);
    entry.original_size = info.value(QStringLiteral("original_size"), -1).toLongLong();
    entry.original_mtime_ms = info.value(QStringLiteral("original_mtime_ms"), -1).toLongLong();
    if (entry.original.isEmpty() || QFileInfo(entry.file).size() <= 0) {
      QDir(path).removeRecursively();  // 쓰다 만 것
      continue;
    }
    entries.push_back(std::move(entry));
  }
  std::ranges::sort(entries, std::ranges::greater{}, &Entry::saved_at);
  return entries;
}

void remove(const Entry& entry) {
  if (entry.file.isEmpty()) return;
  QFileInfo(entry.file).dir().removeRecursively();
}

QString Slot::prepare(const QString& original) {
  const QString absolute = QFileInfo(original).absoluteFilePath();
  const QString dir = dir_for(absolute);
  if (!lock_ || dir != dir_) {
    discard();
    if (!QDir().mkpath(root())) return {};
    auto lock = make_lock(dir);
    if (!lock->tryLock(0)) return {};
    lock_ = std::move(lock);
    dir_ = dir;
  }
  original_ = absolute;
  if (!QDir().mkpath(dir_)) return {};
  QFile::setPermissions(root(), kOwnerOnly);
  QFile::setPermissions(dir_, kOwnerOnly);
  return document_in(dir_);
}

bool Slot::commit() {
  if (!lock_) return false;
  const QFileInfo original(original_);
  QSettings info(info_in(dir_), QSettings::IniFormat);
  info.setValue(QStringLiteral("original"), original_);
  info.setValue(QStringLiteral("saved_at"),
                QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
  info.setValue(QStringLiteral("original_size"), original.exists() ? original.size() : -1);
  info.setValue(QStringLiteral("original_mtime_ms"),
                original.exists() ? original.lastModified().toMSecsSinceEpoch() : -1);
  info.sync();
  return info.status() == QSettings::NoError;
}

bool Slot::adopt(const Entry& entry) {
  const QString dir = QFileInfo(entry.file).absolutePath();
  if (lock_ && dir == dir_) return true;
  discard();
  auto lock = make_lock(dir);
  if (!lock->tryLock(0)) return false;
  lock_ = std::move(lock);
  dir_ = dir;
  original_ = entry.original;
  return true;
}

void Slot::discard() {
  if (!lock_) return;
  QDir(dir_).removeRecursively();
  lock_.reset();  // 잠금 파일도 지운다
  dir_.clear();
  original_.clear();
}

}  // namespace onpdf::app::recovery
