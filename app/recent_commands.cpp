#include "recent_commands.h"

namespace onpdf::app {

QStringList push_recent(QStringList list, const QString& id, int limit) {
  if (id.isEmpty()) return list;
  list.removeAll(id);
  list.prepend(id);
  while (list.size() > limit) list.removeLast();
  return list;
}

}  // namespace onpdf::app
