/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard.
 *
 * OpenBoard is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 3 of the License,
 * with a specific linking exception for the OpenSSL project's
 * "OpenSSL" library (or with modified versions of it that use the
 * same license as the "OpenSSL" library).
 *
 * OpenBoard is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with OpenBoard. If not, see <http://www.gnu.org/licenses/>.
 */

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#include "document/UBDocumentToc.h"
#include "document/UBTocSerializer.h"

class UBDocumentTocTest : public QObject
{
    Q_OBJECT

private slots:
    void structuralRevisionSurvivesReloadAndRejectsABA();
    void storageIdsAreNotReusedAfterRemovalOrCopy();
    void failedSaveCanBeRetried();
    void legacyMetadataIsUpgradedWithoutChangingPages();
    void invalidInputDoesNotPartiallyReplaceOutput();
    void checkpointRestoresAnUnpublishedChange();
    void storageIdsAreIndependentOfPageOrder();
};

void UBDocumentTocTest::structuralRevisionSurvivesReloadAndRejectsABA()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    UBDocumentToc toc(directory.path());
    const auto first = QUuid::createUuid();
    QCOMPARE(toc.insert(0), 0);
    toc.setUuid(0, first);
    QCOMPARE(toc.insert(1), 1);
    toc.setUuid(1, QUuid::createUuid());
    const auto revision = toc.revision();
    toc.setAssets(0, {"images/example.svg"});
    toc.setUuid(0, first);
    toc.move(0, 0);
    toc.remove(-1);
    QCOMPARE(toc.revision(), revision);
    QVERIFY(toc.save());

    UBDocumentToc loaded(directory.path());
    QVERIFY(loaded.load());
    QCOMPARE(loaded.revision(), revision);
    QCOMPARE(loaded.uuid(0), first);
    loaded.move(0, 1);
    QVERIFY(loaded.revision() != revision);
    loaded.move(1, 0);
    QCOMPARE(loaded.uuid(0), first);
    QVERIFY(loaded.revision() != revision);
    loaded.unsetAssets(0);
    QVERIFY(loaded.save());
    UBDocumentToc reloaded(directory.path());
    QVERIFY(reloaded.load());
    QVERIFY(!reloaded.hasAssetsEntry(0));
    QCOMPARE(reloaded.revision(), loaded.revision());
}

void UBDocumentTocTest::storageIdsAreNotReusedAfterRemovalOrCopy()
{
    QTemporaryDir source;
    QTemporaryDir target;
    UBDocumentToc toc(source.path());
    toc.setPageId(0, 12);
    toc.setUuid(0, QUuid::createUuid());
    QCOMPARE(toc.insert(1), 13);
    toc.setUuid(1, QUuid::createUuid());
    toc.remove(1);
    QVERIFY(toc.save());
    UBDocumentToc loaded(source.path());
    QVERIFY(loaded.load());
    QCOMPARE(loaded.insert(1), 14);
    UBDocumentToc copy(loaded, target.path());
    QVERIFY(copy.revision() != loaded.revision());
    QCOMPARE(copy.insert(2), 15);
    QCOMPARE(copy.findUuid({}), -1);
}

void UBDocumentTocTest::storageIdsAreIndependentOfPageOrder()
{
    QTemporaryDir directory;
    UBDocumentToc toc(directory.path());
    toc.setPageId(0, 7);
    toc.setUuid(0, QUuid::createUuid());
    toc.setPageId(1, 12);
    toc.setUuid(1, QUuid::createUuid());
    QCOMPARE(toc.findPageId(7), 0);
    QCOMPARE(toc.findPageId(12), 1);
    QCOMPARE(toc.findPageId(0), -1);
    QCOMPARE(toc.findPageId(-1), -1);
    toc.move(0, 1);
    QCOMPARE(toc.findPageId(7), 1);
    const auto revision = toc.revision();
    toc.reservePageId(42);
    QCOMPARE(toc.revision(), revision);
    QVERIFY(toc.save());
    UBDocumentToc loaded(directory.path());
    QVERIFY(loaded.load());
    QCOMPARE(loaded.findPageId(7), 1);
    QCOMPARE(loaded.insert(2), 43);
}

void UBDocumentTocTest::failedSaveCanBeRetried()
{
    QTemporaryDir directory;
    UBDocumentToc toc(directory.path());
    toc.insert(0);
    toc.setUuid(0, QUuid::createUuid());
    QVERIFY(toc.save());
    const auto originalRevision = toc.revision();
    const auto filename = directory.filePath("toc.json");
    const auto backup = directory.filePath("original.json");
    QVERIFY(QFile::rename(filename, backup));
    QVERIFY(QDir().mkdir(filename));

    toc.insert(1);
    toc.setUuid(1, QUuid::createUuid());
    QVERIFY(!toc.save());
    QVERIFY(QDir().rmdir(filename));
    QVERIFY(QFile::rename(backup, filename));
    UBDocumentToc unchanged(directory.path());
    QVERIFY(unchanged.load());
    QCOMPARE(unchanged.revision(), originalRevision);
    QCOMPARE(unchanged.pageCount(), 1);

    QVERIFY(toc.save());
    UBDocumentToc retried(directory.path());
    QVERIFY(retried.load());
    QCOMPARE(retried.pageCount(), 2);
    QCOMPARE(retried.revision(), toc.revision());
}

void UBDocumentTocTest::legacyMetadataIsUpgradedWithoutChangingPages()
{
    QTemporaryDir directory;
    const auto uuid = QUuid::createUuid();
    const QJsonObject legacy{{"version", "1.0"}, {"pages", QJsonArray{
        QJsonObject{{"id", 7}, {"uuid", uuid.toString()}, {"assets", QJsonArray{}}}}}};
    QFile file(directory.filePath("toc.json"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    const auto bytes = QJsonDocument(legacy).toJson();
    QCOMPARE(file.write(bytes), static_cast<qint64>(bytes.size()));
    file.close();
    UBDocumentToc toc(directory.path());
    QVERIFY(toc.load());
    QVERIFY(!toc.revision().isNull());
    QCOMPARE(toc.uuid(0), uuid);
    QCOMPARE(toc.pageId(0), 7);
    QVERIFY(toc.save());
    UBDocumentToc upgraded(directory.path());
    QVERIFY(upgraded.load());
    QCOMPARE(upgraded.revision(), toc.revision());
    QCOMPARE(upgraded.insert(1), 8);
}

void UBDocumentTocTest::invalidInputDoesNotPartiallyReplaceOutput()
{
    QTemporaryDir directory;
    const auto validPage = QJsonObject{{"id", 0}, {"uuid", QUuid::createUuid().toString()}};
    const QList<QJsonObject> invalidDocuments{
        {{"version", "1.0"}, {"pages", QJsonArray{validPage, 42}}},
        {{"version", "1.0"}, {"pages", QJsonArray{validPage, validPage}}},
        {{"version", "1.0"}, {"pages", QJsonArray{QJsonObject{{"id", 1.5}}}}},
        {{"version", "1.0"}, {"pages", QJsonArray{QJsonObject{{"id", -1}}}}},
        {{"version", "1.0"}, {"pages", QJsonArray{validPage}}, {"nextPageId", 0}},
        {{"version", "1.0"}, {"pages", QJsonArray{validPage}}, {"revision", "invalid"}}
    };
    for (const auto& document : invalidDocuments)
    {
        QFile file(directory.filePath("toc.json"));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const auto bytes = QJsonDocument(document).toJson();
        QCOMPARE(file.write(bytes), static_cast<qint64>(bytes.size()));
        file.close();
        QVersionNumber version(99, 0);
        QVector<QVariantMap> pages;
        const auto initialRevision = QUuid::createUuid();
        auto revision = initialRevision;
        int nextPageId = 123;
        UBTocJsonSerializer serializer(directory.path());
        QVERIFY(!serializer.load(version, pages, revision, nextPageId));
        QCOMPARE(version, QVersionNumber(99, 0));
        QVERIFY(pages.isEmpty());
        QCOMPARE(revision, initialRevision);
        QCOMPARE(nextPageId, 123);
    }
}

void UBDocumentTocTest::checkpointRestoresAnUnpublishedChange()
{
    QTemporaryDir directory;
    UBDocumentToc toc(directory.path());
    toc.insert(0);
    toc.setUuid(0, QUuid::createUuid());
    const UBDocumentToc checkpoint(toc, directory.path());
    toc.remove(0);
    toc.restoreCheckpoint(checkpoint);
    QCOMPARE(toc.revision(), checkpoint.revision());
    QCOMPARE(toc.uuid(0), checkpoint.uuid(0));
    QVERIFY(toc.save());
    UBDocumentToc loaded(directory.path());
    QVERIFY(loaded.load());
    QCOMPARE(loaded.revision(), checkpoint.revision());
}

QTEST_GUILESS_MAIN(UBDocumentTocTest)
#include "UBDocumentTocTest.moc"
