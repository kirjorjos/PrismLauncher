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

#pragma once

#include "launch/LaunchStep.h"
#include "minecraft/mod/GlobalMods.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

class ConcurrentTask;
class LocalModParseTask;
class MinecraftInstance;
class QThread;

/**
 * Links the instance's global mods into its mods folder for the duration of a launch.
 *
 * See global-mods-spec.md for the behaviour this implements. Everything is planned
 * (including user decisions) before any file is touched, and a journal in the instance
 * directory allows the next launch to undo a run that was killed mid-way.
 */
class PrepareGlobalMods : public LaunchStep {
    Q_OBJECT

   public:
    explicit PrepareGlobalMods(LaunchTask* parent, MinecraftInstance* instance);
    ~PrepareGlobalMods() override;

    void executeTask() override;
    void finalize() override;
    bool canAbort() const override { return false; }

   private slots:
    void onScanFinished();

   private:
    struct ScanEntry {
        QString path;
        QString fileName;
        int precedence = 0;
        LocalModParseTask* task = nullptr;
    };
    struct LinkEntry {
        QString path;
        QString target;
    };
    struct SuppressEntry {
        QString path;
        QString original;
    };

    void applyPlan(const GlobalMods::Plan& plan);
    void restoreState();
    void sweepStaleLinks();
    void replayJournal();
    void writeJournal();
    void removeJournal();
    bool linkFile(const QString& target, const QString& path);
    bool isInsideGlobalRoot(const QString& path) const;
    bool hasGui() const;
    std::optional<GlobalMods::Answer> askUser(const GlobalMods::Conflict& conflict);
    void persistDecisions(const QList<GlobalMods::Decision>& decisions);
    void logLines(const QStringList& lines, MessageLevel level);
    QString journalFile() const;

    MinecraftInstance* m_instance = nullptr;
    ConcurrentTask* m_scanTask = nullptr;
    QThread* m_scanThread = nullptr;
    QList<ScanEntry> m_scanEntries;
    QList<LinkEntry> m_links;
    QList<SuppressEntry> m_suppressed;
    QStringList m_globalDirs;
    QStringList m_linkFailures;
};
