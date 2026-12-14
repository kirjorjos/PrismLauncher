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

#include <QTest>

#include <minecraft/mod/GlobalMods.h>

using namespace GlobalMods;

class GlobalModsTest : public QObject {
    Q_OBJECT

   private:
    static Candidate makeGlobal(const QString& modId, const QString& version, const QString& fileName, int precedence = 0)
    {
        Candidate candidate;
        candidate.modId = modId;
        candidate.name = modId;
        candidate.version = version;
        candidate.path = QStringLiteral("/global/") + fileName;
        candidate.fileName = fileName;
        candidate.isGlobal = true;
        candidate.precedence = precedence;
        return candidate;
    }

    static Candidate makeInstance(const QString& modId, const QString& version, const QString& fileName)
    {
        Candidate candidate;
        candidate.modId = modId;
        candidate.name = modId;
        candidate.version = version;
        candidate.path = QStringLiteral("/instance/") + fileName;
        candidate.fileName = fileName;
        return candidate;
    }

    static QList<Candidate> list(std::initializer_list<Candidate> candidates)
    {
        return QList<Candidate>(candidates);
    }

   private slots:
    void noGlobalCandidates()
    {
        const auto plan = resolve({}, list({ makeInstance(QStringLiteral("sodium"), QStringLiteral("1.0"), QStringLiteral("sodium.jar")) }));

        QVERIFY(plan.toLink.isEmpty());
        QVERIFY(plan.toSuppress.isEmpty());
        QVERIFY(plan.decisions.isEmpty());
        QVERIFY(!plan.cancelled);
    }

    void globalOnly()
    {
        const auto plan = resolve(list({ makeGlobal(QStringLiteral("sodium"), QStringLiteral("1.0"), QStringLiteral("sodium.jar")) }), {});

        QCOMPARE(plan.toLink.size(), 1);
        QCOMPARE(plan.toLink.first().fileName, QStringLiteral("sodium.jar"));
        QVERIFY(plan.toSuppress.isEmpty());
    }

    void equalVersionsPreferGlobal()
    {
        const auto plan = resolve(
            list({ makeGlobal(QStringLiteral("sodium"), QStringLiteral("0.5.0"), QStringLiteral("sodium.jar")) }),
            list({ makeInstance(QStringLiteral("sodium"), QStringLiteral("0.5.0"), QStringLiteral("sodium.jar")) }));

        QCOMPARE(plan.toLink.size(), 1);
        QCOMPARE(plan.toSuppress.size(), 1);
        QVERIFY(plan.decisions.isEmpty());
    }

    void newerGlobalPreferGlobal()
    {
        const auto plan = resolve(
            list({ makeGlobal(QStringLiteral("sodium"), QStringLiteral("0.6.0"), QStringLiteral("sodium.jar")) }),
            list({ makeInstance(QStringLiteral("sodium"), QStringLiteral("0.5.0"), QStringLiteral("sodium.jar")) }));

        QCOMPARE(plan.toLink.size(), 1);
        QCOMPARE(plan.toSuppress.size(), 1);
        QVERIFY(plan.decisions.isEmpty());
    }

    void newerInstanceAsksAndCanPickInstance()
    {
        int prompts = 0;
        QString seenModId;
        QString seenInstanceVersion;
        QString seenGlobalVersion;
        auto ask = [&](const Conflict& conflict) -> std::optional<Answer> {
            prompts++;
            seenModId = conflict.modId;
            seenInstanceVersion = conflict.instanceVersion;
            seenGlobalVersion = conflict.globalVersion;
            Answer answer;
            answer.side = Side::Instance;
            return answer;
        };

        const auto plan = resolve(
            list({ makeGlobal(QStringLiteral("sodium"), QStringLiteral("0.5.0"), QStringLiteral("sodium.jar")) }),
            list({ makeInstance(QStringLiteral("sodium"), QStringLiteral("0.6.0"), QStringLiteral("sodium.jar")) }), {}, ask);

        QCOMPARE(prompts, 1);
        QCOMPARE(seenModId, QStringLiteral("sodium"));
        QCOMPARE(seenInstanceVersion, QStringLiteral("0.6.0"));
        QCOMPARE(seenGlobalVersion, QStringLiteral("0.5.0"));
        QVERIFY(plan.toLink.isEmpty());
        QVERIFY(plan.toSuppress.isEmpty());
        QCOMPARE(plan.decisions.size(), 1);
        QVERIFY(plan.decisions.first().side == Side::Instance);
    }

    void newerInstanceAsksAndCanPickGlobal()
    {
        auto ask = [](const Conflict&) -> std::optional<Answer> {
            Answer answer;
            answer.side = Side::Global;
            return answer;
        };

        const auto plan = resolve(
            list({ makeGlobal(QStringLiteral("sodium"), QStringLiteral("0.5.0"), QStringLiteral("sodium.jar")) }),
            list({ makeInstance(QStringLiteral("sodium"), QStringLiteral("0.6.0"), QStringLiteral("sodium.jar")) }), {}, ask);

        QCOMPARE(plan.toLink.size(), 1);
        QCOMPARE(plan.toSuppress.size(), 1);
        QCOMPARE(plan.decisions.size(), 1);
        QVERIFY(plan.decisions.first().side == Side::Global);
    }

    void headlessFallsBackToGlobal()
    {
        const auto plan = resolve(
            list({ makeGlobal(QStringLiteral("sodium"), QStringLiteral("0.5.0"), QStringLiteral("sodium.jar")) }),
            list({ makeInstance(QStringLiteral("sodium"), QStringLiteral("0.6.0"), QStringLiteral("sodium.jar")) }));

        QCOMPARE(plan.toLink.size(), 1);
        QCOMPARE(plan.toSuppress.size(), 1);
        QVERIFY(!plan.warnings.isEmpty());
        QVERIFY(plan.decisions.isEmpty());
    }

    void unorderableVersionsPreferGlobal()
    {
        const auto plan = resolve(
            list({ makeGlobal(QStringLiteral("sodium"), QString(), QStringLiteral("sodium.jar")) }),
            list({ makeInstance(QStringLiteral("sodium"), QStringLiteral("0.6.0"), QStringLiteral("sodium.jar")) }));

        QCOMPARE(plan.toLink.size(), 1);
        QCOMPARE(plan.toSuppress.size(), 1);
        QVERIFY(!plan.warnings.isEmpty());
    }

    void rememberedChoiceIsUsed()
    {
        bool asked = false;
        auto recall = [](const QString& modId, const QString& instanceVersion,
                         const QString& globalVersion) -> std::optional<Side> {
            if (modId == QStringLiteral("sodium") && instanceVersion == QStringLiteral("0.6.0") &&
                globalVersion == QStringLiteral("0.5.0")) {
                return Side::Instance;
            }
            return std::nullopt;
        };
        auto ask = [&asked](const Conflict&) -> std::optional<Answer> {
            asked = true;
            return std::nullopt;
        };

        const auto plan = resolve(
            list({ makeGlobal(QStringLiteral("sodium"), QStringLiteral("0.5.0"), QStringLiteral("sodium.jar")) }),
            list({ makeInstance(QStringLiteral("sodium"), QStringLiteral("0.6.0"), QStringLiteral("sodium.jar")) }), recall, ask);

        QVERIFY(!asked);
        QVERIFY(plan.toLink.isEmpty());
        QCOMPARE(plan.decisions.size(), 0);
    }

    void disabledCandidatesAreIgnored()
    {
        auto disabledGlobal = makeGlobal(QStringLiteral("sodium"), QStringLiteral("0.6.0"), QStringLiteral("sodium.jar"));
        disabledGlobal.enabled = false;
        auto disabledInstance = makeInstance(QStringLiteral("lithium"), QStringLiteral("0.1.0"), QStringLiteral("lithium.jar"));
        disabledInstance.enabled = false;

        const auto plan = resolve(list({ disabledGlobal }), list({ disabledInstance }));

        QVERIFY(plan.toLink.isEmpty());
        QVERIFY(plan.toSuppress.isEmpty());
    }

    void quiltDirectoriesResolveToQuiltDirectory()
    {
        const auto plan =
            resolve(list({ makeGlobal(QStringLiteral("qsl"), QStringLiteral("6.0.0"), QStringLiteral("qsl.jar"), 0),
                           makeGlobal(QStringLiteral("qsl"), QStringLiteral("6.0.0"), QStringLiteral("qsl.jar"), 1) }),
                    {});

        QCOMPARE(plan.toLink.size(), 1);
        QCOMPARE(plan.toLink.first().precedence, 0);
    }

    void newerDuplicateWinsRegardlessOfPrecedence()
    {
        const auto plan = resolve(list({ makeGlobal(QStringLiteral("qsl"), QStringLiteral("6.0.0"), QStringLiteral("qsl.jar"), 0),
                                         makeGlobal(QStringLiteral("qsl"), QStringLiteral("6.1.0"), QStringLiteral("qsl.jar"), 1) }),
                                  {});

        // Different versions would normally collide on the file name; only the newer candidate must remain.
        QCOMPARE(plan.toLink.size(), 1);
        QCOMPARE(plan.toLink.first().version, QStringLiteral("6.1.0"));
    }

    void fileNameCollisionWithDifferentModIsSkipped()
    {
        const auto plan = resolve(
            list({ makeGlobal(QStringLiteral("sodium"), QStringLiteral("0.5.0"), QStringLiteral("shared.jar")) }),
            list({ makeInstance(QStringLiteral("lithium"), QStringLiteral("0.5.0"), QStringLiteral("shared.jar")) }));

        QVERIFY(plan.toLink.isEmpty());
        QCOMPARE(plan.skipped.size(), 1);
        QVERIFY(!plan.warnings.isEmpty());
    }

    void missingModIdIsNotAConflict()
    {
        const auto plan = resolve(
            list({ makeGlobal(QString(), QStringLiteral("1.0"), QStringLiteral("unnamed.jar")) }),
            list({ makeInstance(QStringLiteral("sodium"), QStringLiteral("1.0"), QStringLiteral("sodium.jar")) }));

        QCOMPARE(plan.toLink.size(), 1);
        QVERIFY(plan.toSuppress.isEmpty());
    }

    void applyToAllAvoidsFurtherPrompts()
    {
        int prompts = 0;
        auto ask = [&prompts](const Conflict&) -> std::optional<Answer> {
            prompts++;
            Answer answer;
            answer.side = Side::Instance;
            answer.applyToAll = true;
            return answer;
        };

        const auto plan = resolve(
            list({ makeGlobal(QStringLiteral("sodium"), QStringLiteral("0.5.0"), QStringLiteral("sodium.jar")),
                   makeGlobal(QStringLiteral("lithium"), QStringLiteral("0.5.0"), QStringLiteral("lithium.jar")) }),
            list({ makeInstance(QStringLiteral("sodium"), QStringLiteral("0.6.0"), QStringLiteral("sodium.jar")),
                   makeInstance(QStringLiteral("lithium"), QStringLiteral("0.6.0"), QStringLiteral("lithium.jar")) }),
            {}, ask);

        QCOMPARE(prompts, 1);
        QVERIFY(plan.toLink.isEmpty());
        QCOMPARE(plan.decisions.size(), 2);
    }

    void cancelStopsTheLaunch()
    {
        auto ask = [](const Conflict&) -> std::optional<Answer> {
            Answer answer;
            answer.cancelled = true;
            return answer;
        };

        const auto plan = resolve(
            list({ makeGlobal(QStringLiteral("sodium"), QStringLiteral("0.5.0"), QStringLiteral("sodium.jar")) }),
            list({ makeInstance(QStringLiteral("sodium"), QStringLiteral("0.6.0"), QStringLiteral("sodium.jar")) }), {}, ask);

        QVERIFY(plan.cancelled);
        QVERIFY(plan.toLink.isEmpty());
    }
};

QTEST_GUILESS_MAIN(GlobalModsTest)

#include "GlobalMods_test.moc"
