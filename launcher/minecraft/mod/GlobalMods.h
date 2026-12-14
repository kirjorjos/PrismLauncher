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

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

/**
 * Resolution of global (shared) mods against an instance's own mods.
 *
 * The logic here is deliberately free of the filesystem, the launch pipeline and
 * any widgets, so that the conflict rules can be unit tested directly.
 */
namespace GlobalMods {

struct Candidate {
    QString modId;
    QString name;
    QString version;
    QString path;
    QString fileName;
    bool isGlobal = false;
    bool enabled = true;
    /// Lower values win ties between global candidates (loader directory order).
    int precedence = 0;
};

enum class Side { Global, Instance };

struct Conflict {
    QString modId;
    QString name;
    QString instanceVersion;
    QString globalVersion;
    QString instancePath;
    QString globalPath;
};

struct Answer {
    Side side = Side::Global;
    bool applyToAll = false;
    /// The user asked for the launch to be aborted.
    bool cancelled = false;
};

struct Decision {
    QString modId;
    QString instanceVersion;
    QString globalVersion;
    Side side = Side::Global;
};

struct Plan {
    QList<Candidate> toLink;
    QList<Candidate> toSuppress;
    QList<Candidate> skipped;
    QList<Decision> decisions;
    QStringList notes;
    QStringList warnings;
    bool cancelled = false;
};

/// Returns a decision remembered for this instance, if the recorded versions still match.
using Recall = std::function<std::optional<Side>(const QString& modId, const QString& instanceVersion, const QString& globalVersion)>;
/// Asks the user which jar to use. Returns std::nullopt when there is no UI to ask with.
using Ask = std::function<std::optional<Answer>(const Conflict& conflict)>;

Plan resolve(const QList<Candidate>& globalCandidates,
             const QList<Candidate>& instanceCandidates,
             const Recall& recall = {},
             const Ask& ask = {});

}  // namespace GlobalMods
