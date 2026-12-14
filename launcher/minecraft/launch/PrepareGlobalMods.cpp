// SPDX-License-Identifier: GPL-3.0-only
/*
 *  Prism Launcher - Minecraft Launcher
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, version 3.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "PrepareGlobalMods.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QSaveFile>
#include <QThread>
#include <QVBoxLayout>

#include "Application.h"
#include "FileSystem.h"
#include "Json.h"
#include "launch/LaunchTask.h"
#include "minecraft/MinecraftInstance.h"
#include "minecraft/mod/Mod.h"
#include "minecraft/mod/ModFolderModel.h"
#include "minecraft/mod/tasks/LocalModParseTask.h"
#include "settings/SettingsObject.h"
#include "tasks/ConcurrentTask.h"
#include "ui/MainWindow.h"
#include "ui/dialogs/CustomMessageBox.h"

PrepareGlobalMods::PrepareGlobalMods(LaunchTask* parent, MinecraftInstance* instance) : LaunchStep(parent), m_instance(instance) {}

PrepareGlobalMods::~PrepareGlobalMods()
{
    if (m_scanThread) {
        m_scanThread->quit();
        while (!m_scanThread->wait(100)) {
            QCoreApplication::processEvents();
        }
        delete m_scanThread;
        m_scanThread = nullptr;
    }
    // The tasks were moved to the thread above, so only destroy them once it is stopped.
    delete m_scanTask;
    m_scanTask = nullptr;
}

void PrepareGlobalMods::executeTask()
{
    m_globalDirs = m_instance->globalModsDirs();
    if (m_globalDirs.isEmpty()) {
        emitSucceeded();
        return;
    }

    replayJournal();

    for (const auto& dirPath : m_globalDirs) {
        QDir dir(dirPath);
        if (!dir.exists()) {
            continue;
        }

        const auto precedence = static_cast<int>(m_globalDirs.indexOf(dirPath));
        const auto entries = dir.entryInfoList({ QStringLiteral("*.jar"), QStringLiteral("*.litemod") }, QDir::Files | QDir::Readable, QDir::Name);
        for (const auto& info : entries) {
            if (info.fileName().endsWith(QStringLiteral(".disabled"), Qt::CaseInsensitive)) {
                continue;
            }
            m_scanEntries.append({ info.absoluteFilePath(), info.fileName(), precedence, nullptr });
        }
    }

    if (m_scanEntries.isEmpty()) {
        emitSucceeded();
        return;
    }

    setStatus(tr("Scanning global mods..."));

    m_scanThread = new QThread();
    m_scanTask = new ConcurrentTask(tr("Scanning global mods"), 4);
    connect(m_scanTask, &Task::finished, this, &PrepareGlobalMods::onScanFinished, Qt::QueuedConnection);

    int ticket = 0;
    for (auto& entry : m_scanEntries) {
        const auto type = entry.fileName.endsWith(QStringLiteral(".litemod"), Qt::CaseInsensitive) ? ResourceType::LITEMOD
                                                                                                  : ResourceType::ZIPFILE;
        auto* parseTask = new LocalModParseTask(ticket++, type, QFileInfo(entry.path));
        parseTask->moveToThread(m_scanThread);
        entry.task = parseTask;
        m_scanTask->addTask(Task::Ptr(parseTask));
    }

    m_scanThread->start();
    m_scanTask->start();
}

void PrepareGlobalMods::onScanFinished()
{
    if (m_scanThread) {
        m_scanThread->quit();
        m_scanThread->wait();
    }

    QList<GlobalMods::Candidate> globalCandidates;
    for (const auto& entry : m_scanEntries) {
        if (!entry.task || !entry.task->wasSuccessful() || !entry.task->result()) {
            emit logLine(tr("Global mods: could not read %1, skipping it").arg(entry.fileName), MessageLevel::Warning);
            continue;
        }

        const auto& details = entry.task->result()->details;
        GlobalMods::Candidate candidate;
        candidate.modId = details.mod_id;
        candidate.name = details.name.isEmpty() ? entry.fileName : details.name;
        candidate.version = details.version;
        candidate.path = entry.path;
        candidate.fileName = entry.fileName;
        candidate.isGlobal = true;
        candidate.precedence = entry.precedence;
        globalCandidates.append(candidate);
    }

    QList<GlobalMods::Candidate> instanceCandidates;
    for (auto* mod : m_instance->loaderModList()->allMods()) {
        if (!mod->enabled()) {
            continue;
        }

        // A link left behind by an earlier run is global-origin, not part of the pack.
        if (mod->fileinfo().isSymLink() && isInsideGlobalRoot(mod->fileinfo().canonicalFilePath())) {
            continue;
        }

        GlobalMods::Candidate candidate;
        candidate.modId = mod->details().mod_id;
        candidate.name = mod->name();
        candidate.version = mod->version();
        candidate.path = mod->fileinfo().absoluteFilePath();
        candidate.fileName = mod->fileinfo().fileName();
        instanceCandidates.append(candidate);
    }

    const auto choices = Json::toMap(m_instance->settings()->get("GlobalModsChoices").toString());
    auto recall = [choices](const QString& modId, const QString& instanceVersion,
                            const QString& globalVersion) -> std::optional<GlobalMods::Side> {
        const auto it = choices.constFind(modId);
        if (it == choices.constEnd()) {
            return std::nullopt;
        }

        const auto entry = it->toMap();
        if (entry.value(QStringLiteral("instanceVersion")).toString() != instanceVersion ||
            entry.value(QStringLiteral("globalVersion")).toString() != globalVersion) {
            return std::nullopt;
        }

        const auto use = entry.value(QStringLiteral("use")).toString();
        if (use == QStringLiteral("instance")) {
            return GlobalMods::Side::Instance;
        }
        if (use == QStringLiteral("global")) {
            return GlobalMods::Side::Global;
        }
        return std::nullopt;
    };

    auto ask = [this](const GlobalMods::Conflict& conflict) { return askUser(conflict); };

    const auto plan = GlobalMods::resolve(globalCandidates, instanceCandidates, recall, ask);

    logLines(plan.notes, MessageLevel::Launcher);
    logLines(plan.warnings, MessageLevel::Warning);

    if (plan.cancelled) {
        emit logLine(tr("Global mods: launch cancelled at the user's request"), MessageLevel::Fatal);
        emitFailed(tr("Launch cancelled: the mod conflict was not resolved."));
        return;
    }

    if (!plan.decisions.isEmpty()) {
        persistDecisions(plan.decisions);
    }

    applyPlan(plan);
    emitSucceeded();
}

void PrepareGlobalMods::applyPlan(const GlobalMods::Plan& plan)
{
    if (plan.toLink.isEmpty() && plan.toSuppress.isEmpty()) {
        // Still clean up anything an earlier interrupted launch left behind.
        sweepStaleLinks();
        removeJournal();
        return;
    }

    for (const auto& mod : plan.toSuppress) {
        auto disabledPath = mod.path + QStringLiteral(".disabled");
        if (QFileInfo::exists(disabledPath)) {
            disabledPath = FS::getUniqueResourceName(disabledPath);
        }
        m_suppressed.append({ disabledPath, mod.path });
    }

    const QDir modsDir(m_instance->modsRoot());
    FS::ensureFolderPathExists(modsDir.absolutePath());
    for (const auto& mod : plan.toLink) {
        m_links.append({ modsDir.absoluteFilePath(mod.fileName), mod.path });
    }

    writeJournal();

    // Remove links from an earlier run before creating the new ones.
    sweepStaleLinks();

    for (const auto& entry : m_suppressed) {
        if (!QFile::rename(entry.original, entry.path)) {
            const auto message = tr("Global mods: could not disable %1").arg(QFileInfo(entry.original).fileName());
            m_linkFailures.append(message);
            emit logLine(message, MessageLevel::Warning);
        }
    }

    for (const auto& entry : m_links) {
        if (!linkFile(entry.target, entry.path)) {
            const auto message = tr("Global mods: could not link %1").arg(QFileInfo(entry.path).fileName());
            m_linkFailures.append(message);
            emit logLine(message, MessageLevel::Warning);
        }
    }

    if (!m_linkFailures.isEmpty() && hasGui()) {
        auto* box = CustomMessageBox::selectable(APPLICATION->mainWindow(), tr("Some global mods could not be loaded"),
                                                 tr("The following global mods were skipped:\n\n%1").arg(m_linkFailures.join('\n')),
                                                 QMessageBox::Warning);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->show();
    }
}

void PrepareGlobalMods::finalize()
{
    restoreState();
}

void PrepareGlobalMods::restoreState()
{
    for (const auto& link : m_links) {
        const QFileInfo info(link.path);
        if (info.exists() && info.isSymLink() && isInsideGlobalRoot(info.canonicalFilePath())) {
            QFile::remove(link.path);
        }
    }

    for (const auto& entry : m_suppressed) {
        if (QFileInfo::exists(entry.path) && !QFileInfo::exists(entry.original)) {
            if (!QFile::rename(entry.path, entry.original)) {
                emit logLine(tr("Global mods: could not restore %1").arg(QFileInfo(entry.original).fileName()), MessageLevel::Warning);
            }
        }
    }

    removeJournal();
    m_links.clear();
    m_suppressed.clear();
}

void PrepareGlobalMods::sweepStaleLinks()
{
    const QDir modsDir(m_instance->modsRoot());
    if (!modsDir.exists()) {
        return;
    }

    const auto entries = modsDir.entryInfoList(QDir::Files | QDir::System | QDir::NoDotAndDotDot);
    for (const auto& info : entries) {
        if (!info.isSymLink()) {
            continue;
        }
        if (isInsideGlobalRoot(info.canonicalFilePath()) && QFile::remove(info.absoluteFilePath())) {
            emit logLine(tr("Global mods: removed stale link %1").arg(info.fileName()), MessageLevel::Launcher);
        }
    }
}

void PrepareGlobalMods::replayJournal()
{
    QFile file{ journalFile() };
    if (!file.exists()) {
        return;
    }

    if (!file.open(QIODevice::ReadOnly)) {
        emit logLine(tr("Global mods: could not read globalmods-journal.json, ignoring it"), MessageLevel::Warning);
        return;
    }
    const auto document = QJsonDocument::fromJson(file.readAll());
    file.close();

    const auto object = document.object();
    const auto entries = object.value(QStringLiteral("entries")).toArray();
    const QDir instanceDir(m_instance->instanceRoot());

    int recovered = 0;
    for (int i = entries.size() - 1; i >= 0; i--) {
        const auto entry = entries.at(i).toObject();
        const auto path = instanceDir.filePath(entry.value(QStringLiteral("path")).toString());
        const auto kind = entry.value(QStringLiteral("kind")).toString();

        if (kind == QStringLiteral("link")) {
            const QFileInfo info(path);
            if (info.exists() && info.isSymLink() && isInsideGlobalRoot(info.canonicalFilePath()) && QFile::remove(path)) {
                recovered++;
            }
        } else if (kind == QStringLiteral("suppressed")) {
            const auto original = instanceDir.filePath(entry.value(QStringLiteral("original")).toString());
            if (QFileInfo::exists(path) && !QFileInfo::exists(original) && QFile::rename(path, original)) {
                recovered++;
            }
        }
    }

    QFile::remove(journalFile());
    if (recovered > 0) {
        emit logLine(tr("Global mods: recovered incomplete launch state from globalmods-journal.json"), MessageLevel::Warning);
    }
}

void PrepareGlobalMods::writeJournal()
{
    const QDir instanceDir(m_instance->instanceRoot());

    QJsonArray entries;
    for (const auto& link : m_links) {
        QJsonObject entry;
        entry.insert(QStringLiteral("kind"), QStringLiteral("link"));
        entry.insert(QStringLiteral("path"), instanceDir.relativeFilePath(link.path));
        entry.insert(QStringLiteral("target"), link.target);
        entries.append(entry);
    }
    for (const auto& entry : m_suppressed) {
        QJsonObject object;
        object.insert(QStringLiteral("kind"), QStringLiteral("suppressed"));
        object.insert(QStringLiteral("path"), instanceDir.relativeFilePath(entry.path));
        object.insert(QStringLiteral("original"), instanceDir.relativeFilePath(entry.original));
        entries.append(object);
    }

    QJsonObject object;
    object.insert(QStringLiteral("version"), 1);
    object.insert(QStringLiteral("entries"), entries);

    QSaveFile file{ journalFile() };
    if (!file.open(QIODevice::WriteOnly)) {
        emit logLine(tr("Global mods: could not write globalmods-journal.json, launch state will not be recoverable"),
                     MessageLevel::Warning);
        return;
    }
    file.write(QJsonDocument(object).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        emit logLine(tr("Global mods: could not write globalmods-journal.json, launch state will not be recoverable"),
                     MessageLevel::Warning);
    }
}

void PrepareGlobalMods::removeJournal()
{
    QFile::remove(journalFile());
}

bool PrepareGlobalMods::linkFile(const QString& target, const QString& path)
{
    FS::create_link linker(target, path);
    return linker();
}

bool PrepareGlobalMods::isInsideGlobalRoot(const QString& path) const
{
    if (path.isEmpty()) {
        return false;
    }

    auto canonical = QFileInfo(path).canonicalFilePath();
    if (canonical.isEmpty()) {
        return false;
    }

    for (const auto& dir : m_globalDirs) {
        auto root = QFileInfo(dir).canonicalFilePath();
        if (root.isEmpty()) {
            root = QDir(dir).absolutePath();
        }
        if (!root.endsWith(QLatin1Char('/'))) {
            root += QLatin1Char('/');
        }
#ifdef Q_OS_WIN
        if (canonical.startsWith(root, Qt::CaseInsensitive)) {
            return true;
        }
#else
        if (canonical.startsWith(root)) {
            return true;
        }
#endif
    }
    return false;
}

bool PrepareGlobalMods::hasGui() const
{
    return APPLICATION != nullptr && APPLICATION->mainWindow() != nullptr;
}

std::optional<GlobalMods::Answer> PrepareGlobalMods::askUser(const GlobalMods::Conflict& conflict)
{
    if (!hasGui()) {
        return std::nullopt;
    }

    QDialog dialog(APPLICATION->mainWindow());
    dialog.setWindowTitle(tr("Mod conflict: %1").arg(conflict.name.isEmpty() ? conflict.modId : conflict.name));

    auto* layout = new QVBoxLayout(&dialog);
    auto* text = new QLabel(tr("The instance has %1 %2:\n%3\n\nThe global mods folder has %1 %4:\n%5\n\nThe instance jar is newer. "
                               "Which jar should be loaded?")
                                .arg(conflict.name, conflict.instanceVersion, conflict.instancePath, conflict.globalVersion,
                                     conflict.globalPath),
                            &dialog);
    text->setWordWrap(true);
    layout->addWidget(text);

    auto* globalRadio = new QRadioButton(tr("Use global jar (%1)").arg(conflict.globalVersion), &dialog);
    auto* instanceRadio = new QRadioButton(tr("Use instance jar (%1)").arg(conflict.instanceVersion), &dialog);
    globalRadio->setChecked(true);
    layout->addWidget(globalRadio);
    layout->addWidget(instanceRadio);

    auto* applyAll = new QCheckBox(tr("Apply this choice to all remaining conflicts in this launch"), &dialog);
    layout->addWidget(applyAll);

    auto* buttons = new QDialogButtonBox(&dialog);
    auto* loadButton = buttons->addButton(tr("Load"), QDialogButtonBox::AcceptRole);
    auto* cancelButton = buttons->addButton(tr("Cancel Launch"), QDialogButtonBox::RejectRole);
    QObject::connect(loadButton, &QPushButton::clicked, &dialog, &QDialog::accept);
    QObject::connect(cancelButton, &QPushButton::clicked, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    if (dialog.exec() != QDialog::Accepted) {
        GlobalMods::Answer answer;
        answer.cancelled = true;
        return answer;
    }

    GlobalMods::Answer answer;
    answer.side = instanceRadio->isChecked() ? GlobalMods::Side::Instance : GlobalMods::Side::Global;
    answer.applyToAll = applyAll->isChecked();
    return answer;
}

void PrepareGlobalMods::persistDecisions(const QList<GlobalMods::Decision>& decisions)
{
    auto choices = Json::toMap(m_instance->settings()->get("GlobalModsChoices").toString());
    for (const auto& decision : decisions) {
        QVariantMap entry;
        entry.insert(QStringLiteral("instanceVersion"), decision.instanceVersion);
        entry.insert(QStringLiteral("globalVersion"), decision.globalVersion);
        entry.insert(QStringLiteral("use"), decision.side == GlobalMods::Side::Instance ? QStringLiteral("instance") : QStringLiteral("global"));
        choices.insert(decision.modId, entry);
    }
    m_instance->settings()->set("GlobalModsChoices", Json::fromMap(choices));
}

void PrepareGlobalMods::logLines(const QStringList& lines, MessageLevel level)
{
    for (const auto& line : lines) {
        emit logLine(line, level);
    }
}

QString PrepareGlobalMods::journalFile() const
{
    return FS::PathCombine(m_instance->instanceRoot(), QStringLiteral("globalmods-journal.json"));
}
