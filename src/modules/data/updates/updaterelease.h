#ifndef KARTEND_UPDATERELEASE_H
#define KARTEND_UPDATERELEASE_H

#include <optional>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QVersionNumber>

namespace KartendUpdates {

enum class Package { Managed, AppImage, WindowsInstaller, WindowsPortable };

// ELF identification bytes followed by the type-2 AppImage marker.
inline constexpr int kImageHeaderSize = 11;
[[nodiscard]] bool hasImageHeader(const QByteArray &header);

struct Installation {
  Package package = Package::Managed;
  QString imagePath;
  quint64 device = 0;
  quint64 inode = 0;

  [[nodiscard]] static Installation current();
  [[nodiscard]] bool canReplaceImage() const;
};

struct Release {
  QVersionNumber version;
  QString fileName;
  qint64 size = 0;
  QByteArray sha256;

  [[nodiscard]] QUrl notesUrl() const;
  [[nodiscard]] QUrl downloadUrl() const;
};

// Kartend publishes stable vX.Y.Z tags. A valid release can precede its
// platform assets (the Windows and AppImage jobs finish independently).
[[nodiscard]] std::optional<Release> parseRelease(const QByteArray &json, Package package);
[[nodiscard]] bool allowedRedirect(const QUrl &url);

} // namespace KartendUpdates

#endif // KARTEND_UPDATERELEASE_H
