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

#include "GlobalMods.h"

#include <QCoreApplication>
#include <QHash>
#include <QSet>

#include <compare>

#include "Version.h"

namespace GlobalMods {

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("GlobalMods", text);
}

std::strong_ordering compareVersions(const QString& first, const QString& second)
{
    if (first.isEmpty() && second.isEmpty()) {
        return std::strong_ordering::equal;
    }
    if (first.isEmpty()) {
        return std::strong_ordering::less;
    }
    if (second.isEmpty()) {
        return std::strong_ordering::greater;
    }
    return Version(first) <=> Version(second);
}

QString describe(const Candidate& candidate)
{
    return candidate.version.isEmpty() ? candidate.name : QStringLiteral("%1 %2").arg(candidate.name, candidate.version);
}

/// Keeps one copy per mod ID, preferring the highest version and then the loader directory
/// earliest in the precedence list (Quilt's `quilt/` over its `fabric/`).
QList<Candidate> reduceGlobalCandidates(const QList<Candidate>& candidates, Plan& plan)
{
    QList<Candidate> unique;
    QHash<QString, int> indexById;
    for (const auto& candidate : candidates) {
        if (candidate.modId.isEmpty()) {
            unique.append(candidate);
            continue;
        }

        auto indexIt = indexById.constFind(candidate.modId);
        if (indexIt == indexById.constEnd()) {
            indexById.insert(candidate.modId, static_cast<int>(unique.size()));
            unique.append(candidate);
            continue;
        }

        auto& existing = unique[*indexIt];
        const auto comparison = compareVersions(candidate.version, existing.version);
        const bool useCandidate =
            comparison > 0 || (comparison == std::strong_ordering::equal && candidate.precedence < existing.precedence);

        if (useCandidate) {
            plan.notes << tr("Global mods: %1 wins over %2 for the same mod").arg(describe(candidate), describe(existing));
            existing = candidate;
        } else {
            plan.notes << tr("Global mods: %1 wins over %2 for the same mod").arg(describe(existing), describe(candidate));
        }
    }
    return unique;
}

}  // namespace

Plan resolve(const QList<Candidate>& globalCandidates, const QList<Candidate>& instanceCandidates, const Recall& recall, const Ask& ask)
{
    Plan plan;

    QList<Candidate> globals;
    for (const auto& candidate : globalCandidates) {
        if (!candidate.enabled) {
            plan.notes << tr("Global mods: ignoring disabled %1").arg(candidate.fileName);
            continue;
        }
        globals.append(candidate);
    }
    globals = reduceGlobalCandidates(globals, plan);

    QList<Candidate> instances;
    for (const auto& candidate : instanceCandidates) {
        if (!candidate.enabled) {
            continue;
        }
        instances.append(candidate);
    }

    QHash<QString, Candidate> instanceById;
    for (const auto& candidate : instances) {
        if (candidate.modId.isEmpty()) {
            continue;
        }

        auto it = instanceById.find(candidate.modId);
        if (it == instanceById.end()) {
            instanceById.insert(candidate.modId, candidate);
            continue;
        }

        if (compareVersions(candidate.version, it->version) > 0) {
            plan.warnings << tr("Global mods: the instance has several jars for %1, using %2").arg(candidate.modId, candidate.fileName);
            *it = candidate;
        } else {
            plan.warnings << tr("Global mods: the instance has several jars for %1, ignoring %2").arg(candidate.modId, candidate.fileName);
        }
    }

    std::optional<Side> forcedSide;
    QSet<QString> suppressedPaths;

    for (const auto& global : globals) {
        if (global.modId.isEmpty()) {
            plan.notes << tr("Global mods: %1 has no mod ID, linking it unconditionally").arg(global.fileName);
            plan.toLink << global;
            continue;
        }

        auto instanceIt = instanceById.constFind(global.modId);
        if (instanceIt == instanceById.constEnd()) {
            plan.toLink << global;
            continue;
        }
        const auto& instance = *instanceIt;

        bool globalWins = true;
        if (global.version.isEmpty() || instance.version.isEmpty()) {
            plan.warnings << tr("Global mods: cannot order versions for %1 (%2 vs %3); using the global jar")
                                 .arg(global.modId, global.version, instance.version);
        } else {
            globalWins = (Version(global.version) <=> Version(instance.version)) >= 0;
        }

        if (globalWins) {
            plan.toLink << global;
            suppressedPaths.insert(instance.path);
            plan.notes << tr("Global mods: %1 wins over the instance copy for %2").arg(describe(global), global.modId);
            continue;
        }

        // The instance jar is strictly newer, so the user decides.
        Side side = Side::Global;
        std::optional<Side> remembered;
        if (recall) {
            remembered = recall(global.modId, instance.version, global.version);
        }

        if (forcedSide.has_value()) {
            side = *forcedSide;
            plan.decisions << Decision{ global.modId, instance.version, global.version, side };
        } else if (remembered.has_value()) {
            side = *remembered;
            plan.notes << tr("Global mods: remembered choice for %1").arg(global.modId);
        } else {
            Conflict conflict{ global.modId,          global.name,     instance.version, global.version,
                               instance.path,         global.path };
            auto answer = ask ? ask(conflict) : std::nullopt;
            if (!answer) {
                side = Side::Global;
                plan.warnings << tr("Global mods: instance %1 is newer than global %2; no UI to ask, using the global jar")
                                     .arg(describe(instance), global.version);
            } else if (answer->cancelled) {
                plan.cancelled = true;
                return plan;
            } else {
                side = answer->side;
                plan.decisions << Decision{ global.modId, instance.version, global.version, side };
                if (answer->applyToAll) {
                    forcedSide = side;
                }
            }
        }

        if (side == Side::Instance) {
            plan.skipped << global;
            plan.notes << tr("Global mods: keeping the instance copy of %1 over the global one").arg(global.modId);
        } else {
            plan.toLink << global;
            suppressedPaths.insert(instance.path);
            plan.notes << tr("Global mods: %1 wins over the instance copy for %2").arg(describe(global), global.modId);
        }
    }

    for (const auto& instance : instances) {
        if (suppressedPaths.contains(instance.path)) {
            plan.toSuppress << instance;
        }
    }

    QSet<QString> takenFileNames;
    for (const auto& instance : instances) {
        if (!suppressedPaths.contains(instance.path)) {
            takenFileNames.insert(instance.fileName);
        }
    }

    QList<Candidate> links;
    for (const auto& global : plan.toLink) {
        if (takenFileNames.contains(global.fileName)) {
            plan.warnings << tr("Global mods: not linking %1, the instance already has a different mod with that file name")
                                 .arg(global.fileName);
            plan.skipped << global;
            continue;
        }
        takenFileNames.insert(global.fileName);
        links << global;
    }
    plan.toLink = links;

    return plan;
}

}  // namespace GlobalMods
