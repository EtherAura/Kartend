#ifndef DATLIBRARYDISCOVERY_H
#define DATLIBRARYDISCOVERY_H

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>

#include <functional>
#include <memory>
#include <vector>

#include "datlibraryscan.h"
#include "pathutils.h"

namespace DatLibraryDiscovery {

struct ScanOptions {
  // A library is a curated set of catalogues. Bound the work if the user
  // chooses a much larger folder.
  int candidateLimit = 5000;
  bool exposeHiddenForTest = false;
  std::function<void(const QString &)> directoryOpened;
  std::function<void(const QString &)> candidateYielded;
};

class Walker {
public:
  Walker(const QString &root, const ScanOptions &options) : m_options(options) {
    openDirectory(root);
  }

  [[nodiscard]] QFileInfo nextCatalogue() {
    while (!m_directories.empty()) {
      auto &entries = *m_directories.back();
      if (!entries.hasNext()) {
        m_directories.pop_back();
        continue;
      }
      entries.next();
      const QFileInfo entry = entries.fileInfo();
      if (!entry.isDir()) {
        if (m_options.candidateYielded) {
          m_options.candidateYielded(entry.filePath());
        }
        return entry;
      }
      if (!PathUtils::hasDotDirectoryComponent(entry.fileName())) {
        openDirectory(entry.filePath());
      }
    }
    return {};
  }

private:
  void openDirectory(const QString &path) {
    // AllDirs lets directories through the catalogue name filters. Descend
    // as each eligible child is encountered, preserving depth-first order.
    auto filters =
        QDir::Files | QDir::Dirs | QDir::AllDirs | QDir::NoDotAndDotDot | QDir::NoSymLinks;
    if (m_options.exposeHiddenForTest) {
      filters |= QDir::Hidden;
    }
    m_directories.push_back(std::make_unique<QDirIterator>(
        path, QStringList{QStringLiteral("*.dat"), QStringLiteral("*.xml")}, filters));
    if (m_options.directoryOpened) {
      m_options.directoryOpened(path);
    }
  }

  const ScanOptions &m_options;
  std::vector<std::unique_ptr<QDirIterator>> m_directories;
};

// Internal entry point shared by the production scan and filesystem tests.
[[nodiscard]] DatLibraryScan::ScanResult
scan(const QString &libraryRoot, const QList<DatCollectionMatch::CollectionInfo> &collections,
     const QSet<QString> &dismissedKeys, const ScanOptions &options);

} // namespace DatLibraryDiscovery

#endif // DATLIBRARYDISCOVERY_H
