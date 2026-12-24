#include "bottleslibrary.h"

#include <algorithm>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QSet>
#include <QStringView>
#include <QTextStream>

namespace BottlesLibrary {

namespace {

/// Leading-space count. PyYAML never emits tabs, so a tab means this is not a
/// file we understand and the caller bails out.
int indentOf(const QString &line, bool &sawTab) {
  int indent = 0;
  for (const QChar c : line) {
    if (c == QLatin1Char('\t')) {
      sawTab = true;
      return indent;
    }
    if (c != QLatin1Char(' ')) {
      break;
    }
    ++indent;
  }
  return indent;
}

bool appendDoubleQuotedEscape(const QString &value, qsizetype &index, QString &out) {
  const QChar escape = value.at(index);
  constexpr QStringView simpleEscapes(u"0abtnvfre \"/\\N_LP");
  constexpr char16_t replacements[] = u"\0\a\b\t\n\v\f\r\x1B \"/\\\u0085\u00A0\u2028\u2029";
  const qsizetype simpleIndex = simpleEscapes.indexOf(escape);
  if (simpleIndex >= 0) {
    out.append(QChar(replacements[simpleIndex]));
    return true;
  }

  constexpr QStringView hexEscapes(u"xuU");
  constexpr int digitCounts[] = {2, 4, 8};
  const qsizetype hexIndex = hexEscapes.indexOf(escape);
  if (hexIndex < 0 || value.size() - index - 1 < digitCounts[hexIndex]) {
    return false;
  }

  constexpr QStringView hexDigits(u"0123456789abcdef");
  char32_t codePoint = 0;
  for (int i = 0; i < digitCounts[hexIndex]; ++i) {
    const QChar c = value.at(++index);
    const qsizetype digit = hexDigits.indexOf(c.toLower());
    if (digit < 0) {
      return false;
    }
    codePoint = (codePoint << 4) | static_cast<char32_t>(digit);
  }
  if (codePoint > 0x10FFFF || QChar::isSurrogate(codePoint)) {
    return false;
  }
  out.append(QString::fromUcs4(&codePoint, 1));
  return true;
}

/// Scalar value as written by PyYAML: plain, single-quoted ('' escapes a
/// quote) or double-quoted (backslash escapes). Block scalars (`|`, `>`) and
/// flow collections are reported as unsupported so the caller can skip the
/// entry instead of storing half a value.
bool scalarValue(const QString &raw, QString &out) {
  const QString value = raw.trimmed();
  if (value.isEmpty()) {
    out.clear();
    return true;
  }
  const QChar first = value.at(0);
  if (first == QLatin1Char('|') || first == QLatin1Char('>') || first == QLatin1Char('&') ||
      first == QLatin1Char('*') || first == QLatin1Char('[')) {
    return false;
  }
  if (first == QLatin1Char('{')) {
    // `{}` is how the dumper writes an empty mapping; a populated flow
    // mapping is not a shape this reader claims to handle.
    out.clear();
    return value == QLatin1String("{}");
  }
  if (first == QLatin1Char('\'')) {
    QString unquoted;
    for (qsizetype i = 1; i < value.size(); ++i) {
      if (value.at(i) == QLatin1Char('\'')) {
        if (i + 1 < value.size() && value.at(i + 1) == QLatin1Char('\'')) {
          unquoted.append(QLatin1Char('\''));
          ++i;
          continue;
        }
        out = unquoted;
        return true;
      }
      unquoted.append(value.at(i));
    }
    return false; // unterminated
  }
  if (first == QLatin1Char('"')) {
    QString unquoted;
    for (qsizetype i = 1; i < value.size(); ++i) {
      const QChar c = value.at(i);
      if (c == QLatin1Char('\\') && i + 1 < value.size()) {
        if (!appendDoubleQuotedEscape(value, ++i, unquoted)) {
          return false;
        }
        continue;
      }
      if (c == QLatin1Char('"')) {
        out = unquoted;
        return true;
      }
      unquoted.append(c);
    }
    return false; // unterminated
  }
  out = value;
  return true;
}

/// Splits `key: value` at the first `: ` (or a trailing bare `:`), which is
/// the only place PyYAML puts an unquoted key/value separator.
bool splitKeyValue(const QString &line, QString &key, QString &value, bool &opensBlock) {
  const QString trimmed = line.trimmed();
  if (trimmed.startsWith(QLatin1Char('-')) || trimmed.startsWith(QLatin1Char('#'))) {
    return false; // list items and comments are not shapes this reader needs
  }
  if (trimmed.endsWith(QLatin1Char(':'))) {
    key = trimmed.left(trimmed.size() - 1).trimmed();
    value.clear();
    opensBlock = true;
    return !key.isEmpty();
  }
  const qsizetype sep = trimmed.indexOf(QLatin1String(": "));
  if (sep <= 0) {
    return false;
  }
  key = trimmed.left(sep).trimmed();
  value = trimmed.mid(sep + 2);
  opensBlock = false;
  return !key.isEmpty();
}

QString unquotedKey(const QString &key) {
  QString out;
  if (scalarValue(key, out)) {
    return out;
  }
  return key;
}

/// Canonical directories under `<dataDir>/bottles/`, in entry-name order. One
/// reached under several names (symlinks) is listed once.
QStringList bottleDirectories(const QString &dataDir) {
  QStringList directories;
  if (dataDir.isEmpty()) {
    return directories;
  }
  const QDir root(dataDir + QStringLiteral("/bottles"));
  const QStringList names = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
  QSet<QString> seenDirectories;
  for (const QString &name : names) {
    const QString directory = QFileInfo(root.filePath(name)).canonicalFilePath();
    if (directory.isEmpty() || seenDirectories.contains(directory)) {
      continue;
    }
    seenDirectories.insert(directory);
    directories.append(directory);
  }
  return directories;
}

Bottle readBottle(const QString &directory) {
  return parseConfig(directory + QStringLiteral("/bottle.yml"));
}

} // namespace

auto parseConfig(const QString &configPath) -> Bottle {
  Bottle bottle;
  QFile file(configPath);
  if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
    return bottle;
  }

  // Three nesting levels are enough: the document, the External_Programs
  // mapping, and one program's fields.
  constexpr int kNoIndent = -1;
  int programsIndent = kNoIndent; // indent of the External_Programs key
  int entryIndent = kNoIndent;    // indent of each program's own key
  int fieldIndent = kNoIndent;    // indent of a program's own fields
  Program current;
  bool currentValid = false;
  const auto flush = [&bottle, &current, &currentValid]() {
    if (currentValid && !current.name.isEmpty()) {
      bottle.programs.append(current);
    }
    current = Program();
    currentValid = false;
  };

  QTextStream in(&file);
  while (!in.atEnd()) {
    const QString line = in.readLine();
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')) ||
        trimmed.startsWith(QLatin1String("---")) || trimmed.startsWith(QLatin1String("..."))) {
      continue;
    }
    bool sawTab = false;
    const int indent = indentOf(line, sawTab);
    if (sawTab) {
      return {}; // not the dumper's output — refuse the whole file
    }

    QString key;
    QString value;
    bool opensBlock = false;
    const bool isMapping = splitKeyValue(line, key, value, opensBlock);

    if (indent == 0) {
      flush();
      programsIndent = kNoIndent;
      entryIndent = kNoIndent;
      fieldIndent = kNoIndent;
      if (!isMapping) {
        continue;
      }
      if (key == QLatin1String("Name")) {
        QString parsed;
        if (scalarValue(value, parsed)) {
          bottle.name = parsed;
        }
      } else if (key == QLatin1String("External_Programs") && opensBlock) {
        programsIndent = indent;
      }
      continue;
    }

    if (programsIndent == kNoIndent) {
      continue; // inside some other block we do not read
    }
    if (!isMapping) {
      continue;
    }

    if (entryIndent == kNoIndent || indent == entryIndent) {
      // A program's own key (its uuid). Its fields follow, indented deeper.
      flush();
      fieldIndent = kNoIndent;
      if (!opensBlock) {
        continue; // `uuid: {}` — an entry with no fields
      }
      entryIndent = indent;
      currentValid = true;
      continue;
    }
    if (indent < entryIndent) {
      // Dedent out of External_Programs into another top-level-ish block.
      flush();
      programsIndent = kNoIndent;
      entryIndent = kNoIndent;
      fieldIndent = kNoIndent;
      continue;
    }
    if (!currentValid) {
      continue;
    }
    if (fieldIndent == kNoIndent) {
      fieldIndent = indent;
    }
    if (indent > fieldIndent) {
      // Inside a nested block belonging to one field (a program's
      // `environment:` map, say). Its keys are NOT the program's own — and
      // some of them share names with the ones read here — so the whole
      // subtree is skipped.
      continue;
    }
    if (opensBlock) {
      continue; // this field is itself a block; only its subtree follows
    }

    QString parsed;
    if (!scalarValue(value, parsed)) {
      currentValid = false; // a shape we do not understand — drop the entry
      continue;
    }
    const QString field = unquotedKey(key);
    if (field == QLatin1String("name")) {
      current.name = parsed;
    } else if (field == QLatin1String("executable")) {
      current.executable = parsed;
    } else if (field == QLatin1String("icon")) {
      // Bottles stores a themed icon name ("com.usebottles.bottles-program")
      // for most programs; only an actual file is usable as artwork.
      if (QDir::isAbsolutePath(parsed) && QFileInfo(parsed).isFile()) {
        current.iconPath = parsed;
      }
    }
  }
  flush();

  for (Program &program : bottle.programs) {
    program.bottle = bottle.name;
  }
  if (bottle.name.isEmpty()) {
    return {}; // a config with no Name cannot be launched against
  }
  std::sort(bottle.programs.begin(), bottle.programs.end(), [](const Program &a, const Program &b) {
    return a.name.localeAwareCompare(b.name) < 0;
  });
  return bottle;
}

auto defaultDataDir() -> QString {
  const QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
  const QString dataHome = environment.value(QStringLiteral("XDG_DATA_HOME"));
  QString home = QDir::homePath();
#ifdef Q_OS_WIN
  // Use the process profile so a redirected USERPROFILE also applies to Bottles discovery.
  const QString profile = environment.value(QStringLiteral("USERPROFILE"));
  if (QDir::isAbsolutePath(profile)) {
    home = QDir::cleanPath(profile);
  }
#endif
  const QStringList candidates = {
      (QDir::isAbsolutePath(dataHome) ? dataHome : home + QStringLiteral("/.local/share")) +
          QStringLiteral("/bottles"),
      home + QStringLiteral("/.var/app/com.usebottles.bottles/data/bottles"),
  };
  for (const QString &dir : candidates) {
    if (QFileInfo(dir + QStringLiteral("/bottles")).isDir()) {
      return dir;
    }
  }
  return {};
}

auto bottles(const QString &dataDir) -> QList<Bottle> {
  QList<Bottle> found;
  const QStringList directories = bottleDirectories(dataDir);
  for (const QString &directory : directories) {
    Bottle bottle = readBottle(directory);
    if (bottle.name.isEmpty() || bottle.programs.isEmpty()) {
      continue;
    }
    for (Program &program : bottle.programs) {
      program.bottleDirectory = directory;
    }
    found.append(bottle);
  }
  return found;
}

auto installedPrograms(const QString &dataDir) -> QList<Program> {
  QList<Program> programs;
  for (const Bottle &bottle : bottles(dataDir)) {
    programs.append(bottle.programs);
  }
  std::sort(programs.begin(), programs.end(), [](const Program &a, const Program &b) {
    if (const int byName = a.name.localeAwareCompare(b.name); byName != 0) {
      return byName < 0;
    }
    if (const int byBottle = a.bottle.localeAwareCompare(b.bottle); byBottle != 0) {
      return byBottle < 0;
    }
    // Same program in two bottles that share a name: keep a fixed order.
    return a.bottleDirectory < b.bottleDirectory;
  });
  return programs;
}

auto isBottleNameAmbiguous(const QString &dataDir, const QString &bottleName) -> bool {
  if (bottleName.isEmpty()) {
    return false; // also what parseConfig() reports for a config it cannot read
  }
  bool found = false;
  const QStringList directories = bottleDirectories(dataDir);
  for (const QString &directory : directories) {
    if (readBottle(directory).name != bottleName) {
      continue;
    }
    if (found) {
      return true;
    }
    found = true;
  }
  return false;
}

auto isBottleNameTakenOver(const QString &dataDir, const QString &directory,
                           const QString &bottleName) -> bool {
  if (bottleName.isEmpty() || !QDir::isAbsolutePath(directory)) {
    return false; // nothing to look for, or no folder recorded
  }
  const QString ownDirectory = QFileInfo(directory).canonicalFilePath();
  if (ownDirectory.isEmpty()) {
    return false; // deleted or moved away
  }
  const QString currentName = readBottle(ownDirectory).name;
  if (currentName.isEmpty() || currentName == bottleName) {
    return false; // no readable bottle there, or not renamed
  }
  const QStringList directories = bottleDirectories(dataDir);
  return std::ranges::any_of(directories, [&](const QString &other) {
    return other != ownDirectory && readBottle(other).name == bottleName;
  });
}

auto stubLaunchArguments(const Program &program) -> QStringList {
  // Completes the Exec line Bottles writes into its own desktop entries:
  // `bottles-cli run -p "<program>" -b "<bottle>" --`, of which the template
  // contributes `run -p <program>`. The trailing `--` terminates option
  // parsing, which matters for a program name that starts with a dash.
  return {QStringLiteral("-b"), program.bottle, QStringLiteral("--")};
}

} // namespace BottlesLibrary
