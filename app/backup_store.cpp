#include "backup_store.h"

#include "onpdf/core/platform/fs_sync.h"
#include "onpdf/core/platform/path.h"

#include "settings.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

namespace onpdf::app::backup {

namespace {

std::filesystem::path fs_path(const QString& path) {
  return onpdf::path_from_utf8(path.toUtf8().toStdString());
}

// from 을 to 옆의 임시 파일로 복사한 뒤 to 로 교체한다. 실패하면 임시 파일을 지운다
bool copy_replace(const QString& from, const QString& to) {
  const QString temp = to + QStringLiteral(".onpdf-tmp");
  QFile::remove(temp);
  if (!QFile::copy(from, temp)) return false;
  // QFile::copy 는 원본 권한을 따라간다. 읽기 전용 원본이어도 교체할 수 있도록 쓰기를 연다
  QFile::setPermissions(temp, QFile::permissions(temp) | QFileDevice::WriteOwner);
  const auto temp_path = fs_path(temp);
  if (!platform::flush_file_to_disk(temp_path) || !platform::replace_file(temp_path, fs_path(to))) {
    QFile::remove(temp);
    return false;
  }
  (void)platform::flush_directory(fs_path(QFileInfo(to).absolutePath()));
  return true;
}

}  // namespace

QString root() {
  const QString settings = Settings::default_path();
  if (!settings.isEmpty()) return QFileInfo(settings).dir().filePath(QStringLiteral("backups"));
  return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
      .filePath(QStringLiteral("backups"));
}

QString path_for(const QString& original) {
  const QString absolute = QFileInfo(original).absoluteFilePath();
  const QByteArray key =
      QCryptographicHash::hash(absolute.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
  return QDir(root()).filePath(QString::fromLatin1(key) + QLatin1Char('/') +
                               QFileInfo(original).fileName());
}

bool exists_for(const QString& original) {
  return !original.isEmpty() && QFileInfo::exists(path_for(original));
}

QDateTime time_for(const QString& original) {
  const QFileInfo info(path_for(original));
  return info.exists() ? info.lastModified() : QDateTime();
}

bool make(const QString& original) {
  if (original.isEmpty() || !QFileInfo(original).isFile()) return false;
  const QString target = path_for(original);
  if (!QDir().mkpath(QFileInfo(target).absolutePath())) return false;
  return copy_replace(original, target);
}

bool restore(const QString& original) {
  if (!exists_for(original)) return false;
  return copy_replace(path_for(original), original);
}

}  // namespace onpdf::app::backup
