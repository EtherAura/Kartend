// Checks what `update_translations` does to a catalogue (Kartend-izis0). The
// target once handed lupdate only main.cpp on Qt 6.4, so a refresh would have
// marked nearly every translation obsolete. The test takes the lupdate project
// the configured build generated for the target, points it at a scratch copy of
// kartend_en.ts, and compares the result with a plain `lupdate -recursive src`.
//
// Both runs use the same lupdate, so parser differences between Qt versions
// cancel out. Only the comparison with the tracked catalogue can meet one: an
// older lupdate files some strings under another class (Kartend-376w7), see
// updateKeepsTranslationsAndPlurals().
#include <QtTest/QtTest>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QSet>
#include <QTemporaryDir>
#include <QTextStream>
#include <QXmlStreamReader>

#if !defined(KARTEND_LUPDATE_EXECUTABLE) || !defined(KARTEND_LUPDATE_PROJECT_DIR) ||               \
    !defined(KARTEND_LUPDATE_PROJECT_SCRIPT) || !defined(KARTEND_CMAKE_EXECUTABLE) ||              \
    !defined(KARTEND_BUILD_CONFIG) || !defined(KARTEND_SOURCE_ROOT)
#error "The test's CMake registration must define the lupdate, CMake and source paths"
#endif

namespace {
// Added to the scratch copy only. No source has it, so an update that really
// ran retires it; an lupdate that did nothing would leave it active.
const QString kRetiredContext = QStringLiteral("TranslationUpdateTargetProbe");
const QString kRetiredSource = QStringLiteral("Text that no source file contains");

struct Message {
  QString context;
  QString source;
  QString comment;
  QString type; // empty means finished
  QString translation;
  QStringList pluralForms;
  QString file;
  bool plural = false;

  bool isActive() const {
    return type != QLatin1String("vanished") && type != QLatin1String("obsolete");
  }
  bool hasText() const {
    return plural ? !pluralForms.join(QString()).isEmpty() : !translation.isEmpty();
  }
  bool sameText(const Message &other) const {
    return plural ? pluralForms == other.pluralForms : translation == other.translation;
  }
  QString key() const { return QStringList{context, source, comment}.join(QChar(0x1f)); }
  QString label() const {
    QString line = source;
    line.replace(QLatin1Char('\n'), QLatin1String("\\n"));
    return QStringLiteral("  [%1] \"%2\" (%3)").arg(context, line, file);
  }
};

using Messages = QMap<QString, Message>;

struct Catalogue {
  Messages active;
  Messages inactive;
};

QString readFile(const QString &path, QByteArray *content) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
    return QStringLiteral("cannot read %1: %2").arg(path, file.errorString());
  *content = file.readAll();
  return QString();
}

QString writeFile(const QString &path, const QByteArray &content) {
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size() || !file.flush())
    return QStringLiteral("cannot write %1: %2").arg(path, file.errorString());
  return QString();
}

QString readCatalogue(const QString &path, Catalogue *catalogue) {
  QByteArray content;
  const QString readError = readFile(path, &content);
  if (!readError.isEmpty()) return readError;

  QXmlStreamReader xml(content);
  QString context;
  QString file;
  Message current;
  bool inMessage = false;
  bool inTranslation = false;
  const auto text = [&xml] { return xml.readElementText(QXmlStreamReader::IncludeChildElements); };
  while (!xml.atEnd()) {
    xml.readNext();
    if (xml.isStartElement()) {
      const auto name = xml.name();
      if (name == QLatin1String("message")) {
        inMessage = true;
        current = Message();
        current.context = context;
        current.plural = xml.attributes().value(QLatin1String("numerus")) == QLatin1String("yes");
      } else if (name == QLatin1String("name") && !inMessage) {
        context = text();
      } else if (name == QLatin1String("location") && inMessage) {
        // A message in the same file as the one before it leaves the name out.
        const QString named = xml.attributes().value(QLatin1String("filename")).toString();
        if (!named.isEmpty()) file = named;
        if (current.file.isEmpty()) current.file = file;
      } else if (name == QLatin1String("source") && inMessage) {
        current.source = text();
      } else if (name == QLatin1String("comment") && inMessage) {
        current.comment = text();
      } else if (name == QLatin1String("translation") && inMessage) {
        inTranslation = true;
        current.type = xml.attributes().value(QLatin1String("type")).toString();
      } else if (name == QLatin1String("numerusform") && inTranslation) {
        current.pluralForms << text();
      }
    } else if (xml.isCharacters() && inTranslation) {
      current.translation += xml.text();
    } else if (xml.isEndElement() && xml.name() == QLatin1String("translation")) {
      inTranslation = false;
    } else if (xml.isEndElement() && xml.name() == QLatin1String("message")) {
      inMessage = false;
      (current.isActive() ? catalogue->active : catalogue->inactive).insert(current.key(), current);
    }
  }
  if (xml.hasError()) return QStringLiteral("%1: %2").arg(path, xml.errorString());
  return QString();
}

QString runTool(const QString &program, const QStringList &arguments, const QString &directory) {
  const QString command = program + QLatin1Char(' ') + arguments.join(QLatin1Char(' '));
  QProcess process;
  process.setProcessChannelMode(QProcess::MergedChannels);
  process.setWorkingDirectory(directory);
  process.start(program, arguments);
  if (!process.waitForStarted() || !process.waitForFinished(120000))
    return QStringLiteral("%1\n%2").arg(command, process.errorString());
  if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
    return QStringLiteral("%1\nexit code %2\n%3")
        .arg(command, QString::number(process.exitCode()),
             QString::fromLocal8Bit(process.readAll()));
  return QString();
}

// The file qt_add_lupdate wrote at configure time. Current Qt names it after
// the lupdate target, Qt 6.4 after the target it scans; a multi-config
// generator adds the configuration.
QString findGeneratedProject(QString *path) {
  const QDir directory(QStringLiteral(KARTEND_LUPDATE_PROJECT_DIR));
  const QString config = QStringLiteral(KARTEND_BUILD_CONFIG);
  QStringList names;
  for (const QString &stem :
       {QStringLiteral("kartend_lupdate_project"), QStringLiteral("kartend_project")}) {
    names << stem + QStringLiteral(".cmake");
    if (!config.isEmpty()) names << stem + QLatin1Char('.') + config + QStringLiteral(".cmake");
  }
  QStringList found;
  for (const QString &name : std::as_const(names))
    if (directory.exists(name)) found << name;
  if (found.size() == 1) {
    *path = directory.filePath(found.constFirst());
    return QString();
  }
  if (found.isEmpty())
    return QStringLiteral("no lupdate project in %1, looked for %2; this Qt's qt_add_lupdate may "
                          "name it differently")
        .arg(directory.path(), names.join(QStringLiteral(", ")));
  return QStringLiteral("%1 holds projects from two Qt versions (%2); delete the directory and "
                        "configure again")
      .arg(directory.path(), found.join(QStringLiteral(", ")));
}

// Points every catalogue the project names at `catalogue`, and collects the
// names it had.
QJsonValue withCatalogue(const QJsonValue &value, const QString &catalogue, QStringList *named) {
  if (value.isArray()) {
    QJsonArray entries;
    const QJsonArray original = value.toArray();
    for (const QJsonValue &entry : original) entries.append(withCatalogue(entry, catalogue, named));
    return entries;
  }
  if (!value.isObject()) return value;
  QJsonObject object = value.toObject();
  const QStringList keys = object.keys();
  for (const QString &key : keys) {
    if (key != QLatin1String("translations")) {
      object[key] = withCatalogue(object.value(key), catalogue, named);
      continue;
    }
    const QJsonArray paths = object.value(key).toArray();
    if (paths.isEmpty()) continue;
    for (const QJsonValue &path : paths) named->append(path.toString());
    object[key] = QJsonArray{catalogue};
  }
  return object;
}

QJsonValue withoutSubProjects(const QJsonValue &value) {
  if (value.isArray()) {
    QJsonArray entries;
    const QJsonArray original = value.toArray();
    for (const QJsonValue &entry : original) entries.append(withoutSubProjects(entry));
    return entries;
  }
  QJsonObject object = value.toObject();
  object.remove(QStringLiteral("subProjects"));
  return object;
}

QSet<QString> sourceTexts(const Messages &messages) {
  QSet<QString> texts;
  for (const Message &message : messages) texts.insert(message.source);
  return texts;
}

// Messages of `left` that `right` lacks: the source text itself, or, with
// `sameTextElsewhere`, only its context or comment.
QStringList missingFrom(const Messages &right, const Messages &left, bool sameTextElsewhere) {
  const QSet<QString> texts = sourceTexts(right);
  QStringList labels;
  for (const Message &message : left)
    if (!right.contains(message.key()) && texts.contains(message.source) == sameTextElsewhere)
      labels << message.label();
  return labels;
}

// QtTest cuts a long message short, so lists of strings go to stderr whole;
// ctest shows it with the rest of a failed test's output.
void printAll(const QStringList &lines) {
  if (!lines.isEmpty()) QTextStream(stderr) << lines.join(QLatin1Char('\n')) << '\n';
}
} // namespace

class TestTranslationUpdateTarget : public QObject {
  Q_OBJECT
private slots:
  void initTestCase();
  void configureLessRunReachesEveryKindOfSource();
  void updateMatchesConfigureLessRun_data();
  void updateMatchesConfigureLessRun();
  void updateKeepsTranslationsAndPlurals_data();
  void updateKeepsTranslationsAndPlurals();
  void trackedCatalogueIsUntouched();

private:
  QString update(const QJsonValue &project, const QString &name);
  void addProjectForms();

  QTemporaryDir m_scratch;
  const QString m_sourceRoot = QStringLiteral(KARTEND_SOURCE_ROOT);
  const QString m_trackedPath = m_sourceRoot + QStringLiteral("/translations/kartend_en.ts");
  QByteArray m_trackedContent;
  Catalogue m_tracked;
  Catalogue m_configureLess;
  QMap<QString, Catalogue> m_updated;
};

// Runs lupdate on `project` with a scratch copy of the tracked catalogue in
// place of the real one, as the target does.
QString TestTranslationUpdateTarget::update(const QJsonValue &project, const QString &name) {
  const QString copy = m_scratch.filePath(name + QStringLiteral(".ts"));
  QByteArray content = m_trackedContent;
  const qsizetype end = content.lastIndexOf("</TS>");
  if (end < 0) return QStringLiteral("%1 has no closing TS tag").arg(m_trackedPath);
  content.insert(end, QStringLiteral("<context><name>%1</name><message><source>%2</source>"
                                     "<translation>%2</translation></message></context>\n")
                          .arg(kRetiredContext, kRetiredSource)
                          .toUtf8());
  QString error = writeFile(copy, content);
  if (!error.isEmpty()) return error;

  QStringList named;
  const QJsonValue redirected = withCatalogue(project, copy, &named);
  bool updatesTracked = false;
  for (const QString &path : std::as_const(named))
    updatesTracked = updatesTracked || QFileInfo(path) == QFileInfo(m_trackedPath);
  if (!updatesTracked)
    return QStringLiteral("the project does not update %1, only: %2")
        .arg(m_trackedPath, named.join(QStringLiteral(", ")));

  const QString json = m_scratch.filePath(name + QStringLiteral(".json"));
  const QJsonDocument document = redirected.isArray() ? QJsonDocument(redirected.toArray())
                                                      : QJsonDocument(redirected.toObject());
  error = writeFile(json, document.toJson());
  if (error.isEmpty())
    error = runTool(QStringLiteral(KARTEND_LUPDATE_EXECUTABLE), {QStringLiteral("-project"), json},
                    m_scratch.path());
  return error.isEmpty() ? readCatalogue(copy, &m_updated[name]) : error;
}

void TestTranslationUpdateTarget::initTestCase() {
#if defined(__SANITIZE_THREAD__) || (defined(__has_feature) && __has_feature(thread_sanitizer))
  // Kartend-vbryg: libtsan aborts in its fork hook when QProcess starts lupdate
  // from a QtTest binary (see test_scrapesummarytranslationextraction.cpp).
  QSKIP("libtsan fork CHECK bug — QProcess can't be used here under TSan");
#endif
  const QString script = QStringLiteral(KARTEND_LUPDATE_PROJECT_SCRIPT);
  QVERIFY2(QFileInfo(script).isFile(), qPrintable(script));
  QVERIFY(m_scratch.isValid());

  QString error = readFile(m_trackedPath, &m_trackedContent);
  QVERIFY2(error.isEmpty(), qPrintable(error));
  error = readCatalogue(m_trackedPath, &m_tracked);
  QVERIFY2(error.isEmpty(), qPrintable(error));

  const QString fresh = m_scratch.filePath(QStringLiteral("configureless.ts"));
  error =
      runTool(QStringLiteral(KARTEND_LUPDATE_EXECUTABLE),
              {QStringLiteral("-locations"), QStringLiteral("absolute"),
               QStringLiteral("-recursive"), QStringLiteral("src"), QStringLiteral("-ts"), fresh},
              m_sourceRoot);
  QVERIFY2(error.isEmpty(), qPrintable(error));
  error = readCatalogue(fresh, &m_configureLess);
  QVERIFY2(error.isEmpty(), qPrintable(error));

  // The target's first step: turn the generated file into lupdate's JSON.
  QString generated;
  error = findGeneratedProject(&generated);
  QVERIFY2(error.isEmpty(), qPrintable(error));
  const QString json = m_scratch.filePath(QStringLiteral("generated.json"));
  error = runTool(QStringLiteral(KARTEND_CMAKE_EXECUTABLE),
                  {QStringLiteral("-DIN_FILE=") + generated, QStringLiteral("-DOUT_FILE=") + json,
                   QStringLiteral("-P"), script},
                  m_scratch.path());
  QVERIFY2(error.isEmpty(), qPrintable(error));
  QByteArray content;
  error = readFile(json, &content);
  QVERIFY2(error.isEmpty(), qPrintable(error));
  QJsonParseError parseError;
  const QJsonDocument document = QJsonDocument::fromJson(content, &parseError);
  QVERIFY2(!document.isNull(), qPrintable(parseError.errorString()));
  const QJsonValue project =
      document.isArray() ? QJsonValue(document.array()) : QJsonValue(document.object());

  error = update(project, QStringLiteral("generated"));
  QVERIFY2(error.isEmpty(), qPrintable(error));
  // Qt 6.4 has no sub-projects: its project is the SOURCES of the call and
  // nothing else. Current Qt adds the target's own files as a sub-project, so
  // without it the same call has to be complete too. This is what catches a
  // return to SOURCE_TARGETS on a Qt that understands the keyword.
  error = update(withoutSubProjects(project), QStringLiteral("nosubprojects"));
  QVERIFY2(error.isEmpty(), qPrintable(error));
}

// The baseline must not be empty or partial, or matching it would prove little.
void TestTranslationUpdateTarget::configureLessRunReachesEveryKindOfSource() {
  QSet<QString> kinds;
  for (const Message &message : std::as_const(m_configureLess.active))
    if (!message.file.endsWith(QLatin1String("/main.cpp")))
      kinds.insert(QFileInfo(message.file).suffix());
  for (const QString &kind : {QStringLiteral("cpp"), QStringLiteral("h"), QStringLiteral("ui")})
    QVERIFY2(kinds.contains(kind), qPrintable(kind));
}

void TestTranslationUpdateTarget::addProjectForms() {
  QTest::addColumn<QString>("name");
  QTest::newRow("project as generated") << QStringLiteral("generated");
  QTest::newRow("project without sub-projects") << QStringLiteral("nosubprojects");
}

void TestTranslationUpdateTarget::updateMatchesConfigureLessRun_data() {
  addProjectForms();
}

void TestTranslationUpdateTarget::updateMatchesConfigureLessRun() {
  QFETCH(QString, name);
  const Messages updated = m_updated.value(name).active;
  const Messages &expected = m_configureLess.active;
  qInfo("target: %d source texts in %d entries; lupdate -recursive src: %d in %d",
        int(sourceTexts(updated).size()), int(updated.size()), int(sourceTexts(expected).size()),
        int(expected.size()));

  QStringList differences;
  const auto add = [&differences](const QString &title, const QStringList &labels) {
    if (labels.isEmpty()) return;
    differences << QStringLiteral("%1 %2").arg(QString::number(labels.size()), title);
    printAll(QStringList{differences.constLast()} + labels);
  };
  add(QStringLiteral("entries whose source text the target misses"),
      missingFrom(updated, expected, false));
  add(QStringLiteral("entries whose source text only the target finds"),
      missingFrom(expected, updated, false));
  add(QStringLiteral("entries the target files under another context or comment"),
      missingFrom(updated, expected, true));
  add(QStringLiteral("entries only the target has under this context or comment"),
      missingFrom(expected, updated, true));
  QVERIFY2(differences.isEmpty(), qPrintable(differences.join(QStringLiteral("; ")) +
                                             QStringLiteral(" (each is named on stderr)")));
}

void TestTranslationUpdateTarget::updateKeepsTranslationsAndPlurals_data() {
  addProjectForms();
}

void TestTranslationUpdateTarget::updateKeepsTranslationsAndPlurals() {
  QFETCH(QString, name);
  const Catalogue updated = m_updated.value(name);

  Message retired;
  retired.context = kRetiredContext;
  retired.source = kRetiredSource;
  QVERIFY2(updated.inactive.contains(retired.key()), "lupdate did not update the scratch copy");

  int finished = 0;
  int plurals = 0;
  QStringList problems;
  QStringList notComparable;
  for (const Message &before : std::as_const(m_tracked.active)) {
    // Entries this lupdate does not find in src/ under the tracked context are
    // retired rightly: the string left the source, or an older lupdate files
    // it under another class (Kartend-376w7). They are named below, and
    // updateMatchesConfigureLessRun() still demands the string itself.
    const auto current = m_configureLess.active.constFind(before.key());
    if (current == m_configureLess.active.constEnd() || current->plural != before.plural) {
      notComparable << before.label();
      continue;
    }
    const auto after = updated.active.constFind(before.key());
    if (after == updated.active.constEnd()) {
      problems << QStringLiteral("no longer active:") + before.label();
      continue;
    }
    const bool isFinished = before.type.isEmpty();
    if (isFinished) ++finished;
    if (isFinished && before.plural) ++plurals;
    if (isFinished && !after->type.isEmpty())
      problems << QStringLiteral("no longer finished:") + before.label();
    if (before.hasText() && !after->sameText(before))
      problems << QStringLiteral("translation changed:") + before.label();
  }
  qInfo("%d finished translations compared, %d of them plurals; %d tracked entries this lupdate "
        "does not find under their context (named on stderr)",
        finished, plurals, int(notComparable.size()));
  printAll(notComparable);
  printAll(problems);
  QVERIFY2(problems.isEmpty(),
           qPrintable(QStringLiteral("%1 tracked entries lost by the update (each is named on "
                                     "stderr)")
                          .arg(problems.size())));
  QVERIFY(finished > 0);
  QVERIFY(plurals > 0);
}

void TestTranslationUpdateTarget::trackedCatalogueIsUntouched() {
  QByteArray content;
  const QString error = readFile(m_trackedPath, &content);
  QVERIFY2(error.isEmpty(), qPrintable(error));
  QVERIFY(content == m_trackedContent);
}

QTEST_GUILESS_MAIN(TestTranslationUpdateTarget)
#include "test_translationupdatetarget.moc"
