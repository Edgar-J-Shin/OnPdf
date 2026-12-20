#include "recent_thumbs.h"

#include "settings.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

namespace onpdf::app::recent_thumbs {

QString root() {
  const QString settings = Settings::default_path();
  if (!settings.isEmpty())
    return QFileInfo(settings).dir().filePath(QStringLiteral("recent-thumbs"));
  return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
      .filePath(QStringLiteral("recent-thumbs"));
}

QString path_for(const QString& original) {
  const QString absolute = QFileInfo(original).absoluteFilePath();
  const QByteArray key =
      QCryptographicHash::hash(absolute.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
  return QDir(root()).filePath(QString::fromLatin1(key) + QStringLiteral(".png"));
}

QImage load(const QString& original) {
  if (original.isEmpty()) return {};
  QImage image;
  if (!image.load(path_for(original), "PNG")) return {};
  return image;
}

bool save(const QString& original, const QImage& image) {
  if (original.isEmpty() || image.isNull()) return false;
  if (!QDir().mkpath(root())) return false;
  QSaveFile file(path_for(original));
  if (!file.open(QIODevice::WriteOnly)) return false;
  if (!image.save(&file, "PNG")) {
    file.cancelWriting();
    return false;
  }
  return file.commit();
}

void remove(const QString& original) {
  if (!original.isEmpty()) QFile::remove(path_for(original));
}

void prune(const QStringList& keep) {
  QSet<QString> kept;
  for (const QString& path : keep) kept.insert(QFileInfo(path_for(path)).fileName());
  const QDir dir(root());
  for (const QString& name : dir.entryList({QStringLiteral("*.png")}, QDir::Files)) {
    if (!kept.contains(name)) QFile::remove(dir.filePath(name));
  }
}

}  // namespace onpdf::app::recent_thumbs
