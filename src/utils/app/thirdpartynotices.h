#ifndef THIRDPARTYNOTICES_H
#define THIRDPARTYNOTICES_H

#include <QList>
#include <QString>

/// Credits for third-party material Kartend shows (Kartend-pbzya), listed in
/// Help → About.
///
/// Kartend bundles none of these works. It reads them from the user's own
/// installation of another program, so the credit says where they come from
/// and under which licence, which is what their licences ask of anyone who
/// shows them.
namespace ThirdPartyNotices {

struct Notice {
  QString work;       ///< the work's name, as its authors publish it
  QString use;        ///< what Kartend shows of it (translated)
  QString licence;    ///< the licence's name, e.g. "CC BY 4.0"
  QString licenceUrl; ///< the licence text
  QString sourceUrl;  ///< where the work is published
};

/// Every notice, in the order About lists them.
QList<Notice> notices();

/// The notices as the rich-text section About appends to its text.
QString aboutHtml();

} // namespace ThirdPartyNotices

#endif // THIRDPARTYNOTICES_H
