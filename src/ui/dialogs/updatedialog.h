#ifndef KARTEND_UPDATEDIALOG_H
#define KARTEND_UPDATEDIALOG_H

#include <QDialog>
#include <QTimer>

class QCheckBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QSettings;
class UpdateService;

// One modeless dialog for the window lifetime. Background checks stay
// hidden unless a newer version is available.
class UpdateDialog : public QDialog {
  Q_OBJECT
public:
  explicit UpdateDialog(QWidget *parent, UpdateService *service = nullptr,
                        QSettings *settings = nullptr);

private:
  void scheduleCheck();
  void check();
  void refresh();
  void download();
  void showCompleted();

  UpdateService *m_service;
  QSettings *m_settings;
  QTimer m_timer;
  QCheckBox *m_automatic;
  QLabel *m_status;
  QProgressBar *m_progress;
  QPushButton *m_check;
  QPushButton *m_notes;
  QPushButton *m_download;
  QPushButton *m_close;
  bool m_background = false;
};

#endif // KARTEND_UPDATEDIALOG_H
