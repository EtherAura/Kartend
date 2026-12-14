#include "thirdpartynotices.h"

#include <QCoreApplication>

namespace ThirdPartyNotices {

QList<Notice> notices() {
  return {
      // The sidebar's system icons (Kartend-1kkk2) are read from the icon packs
      // of a local RetroArch installation. They come from libretro's
      // retroarch-assets, whose COPYING is CC BY 4.0 (read 2026-12-13 at
      // libretro/retroarch-assets@db933ee9). CC BY asks for the credit, a link
      // to the licence and the source.
      {QStringLiteral("RetroArch assets (libretro/retroarch-assets)"),
       QCoreApplication::translate(
           "ThirdPartyNotices",
           "System icons in the sidebar, read from your RetroArch installation"),
       QStringLiteral("CC BY 4.0"), QStringLiteral("https://creativecommons.org/licenses/by/4.0/"),
       QStringLiteral("https://github.com/libretro/retroarch-assets")},
  };
}

QString aboutHtml() {
  QString html = QStringLiteral("<p><b>%1</b></p>")
                     .arg(QCoreApplication::translate("ThirdPartyNotices", "Third-party material"));
  for (const Notice &n : notices()) {
    html += QStringLiteral("<p><a href=\"%1\">%2</a><br>%3<br><a href=\"%4\">%5</a></p>")
                .arg(n.sourceUrl.toHtmlEscaped(), n.work.toHtmlEscaped(), n.use.toHtmlEscaped(),
                     n.licenceUrl.toHtmlEscaped(), n.licence.toHtmlEscaped());
  }
  return html;
}

} // namespace ThirdPartyNotices
