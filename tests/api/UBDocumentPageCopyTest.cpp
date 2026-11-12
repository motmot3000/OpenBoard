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

#include "document/UBDocumentPageCopy.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QXmlStreamReader>
#include <QtTest>

namespace
{
const QString documentNamespace = QStringLiteral("http://uniboard.mnemis.com/document");
const QUuid page("{10000000-0000-0000-0000-000000000001}");
const QUuid group("{20000000-0000-0000-0000-000000000002}");
const QUuid item("{30000000-0000-0000-0000-000000000003}");
const QUuid widget("{40000000-0000-0000-0000-000000000004}");

QByteArray scene()
{
    return QStringLiteral("<?xml version=\"1.0\"?><svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:ub=\"%1\" ub:uuid=\"%2\">"
        "<g ub:uuid=\"%3\"><polygon ub:uuid=\"%4\" ub:parent=\"%3\" points=\"0,0 10,10\"/></g>"
        "<g ub:uuid=\"%3\"/>"
        "<foreignObject ub:uuid=\"%5\" ub:src=\"widgets/activity.wgt\">"
        "<ub:preference key=\"reference\" value=\"%4\"/><ub:datastoreEntry key=\"uuid\" value=\"%2\"/>"
        "<span>first</span> <span>second</span></foreignObject>"
        "<groups><group id=\"%3\"><element id=\"%4\"/></group></groups></svg>")
        .arg(documentNamespace, page.toString(), group.toString(), item.toString(), widget.toString()).toUtf8();
}

bool writeFile(const QString& path, const QByteArray& content)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(content) == content.size() && file.flush();
}

QByteArray readFile(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
}

class UBDocumentPageCopyTest : public QObject
{
    Q_OBJECT

private slots:
    void remapsInstancesAndReferencesWithoutChangingResourceOrUserData()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const UBDocumentPageCopy::Files source{directory.filePath("page000.svg"), directory.filePath("page000.thumbnail.jpg")};
        const UBDocumentPageCopy::Files target{directory.filePath("page001.svg"), directory.filePath("page001.thumbnail.jpg")};
        const auto snapshot = QStringLiteral("widgets/%1.png").arg(widget.toString());
        QVERIFY(writeFile(source.scene, scene()));
        QVERIFY(writeFile(source.thumbnail, "thumbnail"));
        QVERIFY(writeFile(directory.filePath("widgets/activity.wgt/index.html"), "activity"));
        QVERIFY(writeFile(directory.filePath(snapshot), "snapshot"));
        QString error;
        auto copy = UBDocumentPageCopy::prepare(source, target, {"widgets/activity.wgt", snapshot}, documentNamespace, &error);
        QVERIFY2(copy, qPrintable(error));
        QVERIFY(copy->pageUuid() != page);
        QCOMPARE(copy->objectIds().size(), 3);
        const auto mapping = copy->objectIds();
        for (auto it = mapping.cbegin(); it != mapping.cend(); ++it)
        {
            QVERIFY(!it.value().isNull());
            QVERIFY(it.value() != it.key());
        }
        const auto result = readFile(target.scene);
        QVERIFY(result.contains("</span> <span>"));
        QXmlStreamReader xml(result);
        int remappedGroups = 0;
        while (!xml.atEnd())
        {
            xml.readNext();
            if (!xml.isStartElement())
                continue;
            const auto attributes = xml.attributes();
            const auto uuid = QUuid(attributes.value(documentNamespace, "uuid").toString());
            if (xml.name() == QLatin1String("svg"))
                QCOMPARE(uuid, copy->pageUuid());
            else if (xml.name() == QLatin1String("g"))
            {
                QCOMPARE(uuid, mapping.value(group));
                ++remappedGroups;
            }
            else if (xml.name() == QLatin1String("polygon"))
            {
                QCOMPARE(uuid, mapping.value(item));
                QCOMPARE(QUuid(attributes.value(documentNamespace, "parent").toString()), mapping.value(group));
            }
            else if (xml.name() == QLatin1String("preference"))
                QCOMPARE(attributes.value("value").toString(), item.toString());
            else if (xml.name() == QLatin1String("datastoreEntry"))
                QCOMPARE(attributes.value("value").toString(), page.toString());
            else if (xml.name() == QLatin1String("group"))
                QCOMPARE(QUuid(attributes.value("id").toString()), mapping.value(group));
            else if (xml.name() == QLatin1String("element"))
                QCOMPARE(QUuid(attributes.value("id").toString()), mapping.value(item));
            else if (xml.name() == QLatin1String("foreignObject"))
                QCOMPARE(attributes.value(documentNamespace, "src").toString(), QStringLiteral("widgets/activity.wgt"));
        }
        QVERIFY(!xml.hasError());
        QCOMPARE(remappedGroups, 2);
        const auto newSnapshot = QStringLiteral("widgets/%1.png").arg(mapping.value(widget).toString());
        QVERIFY(copy->assets().contains(newSnapshot));
        QVERIFY(!copy->assets().contains(snapshot));
        QCOMPARE(readFile(directory.filePath(newSnapshot)), QByteArray("snapshot"));
        QCOMPARE(readFile(target.thumbnail), QByteArray("thumbnail"));
        copy->commit();
        copy.reset();
        QVERIFY(QFileInfo::exists(target.scene));
        QCOMPARE(readFile(source.scene), scene());
    }

    void rollbackRemovesOnlyFilesOwnedByTheUnpublishedCopy()
    {
        QTemporaryDir directory;
        const UBDocumentPageCopy::Files source{directory.filePath("source/page000.svg"), {}};
        const UBDocumentPageCopy::Files target{directory.filePath("target/page000.svg"), {}};
        QVERIFY(writeFile(source.scene, scene()));
        QVERIFY(writeFile(directory.filePath("source/pictures/shared.svg"), "same"));
        QVERIFY(writeFile(directory.filePath("target/pictures/shared.svg"), "same"));
        QVERIFY(writeFile(directory.filePath("source/widgets/activity.wgt/index.html"), "activity"));
        auto copy = UBDocumentPageCopy::prepare(source, target, {"pictures/shared.svg", "widgets/activity.wgt"}, documentNamespace);
        QVERIFY(copy);
        QVERIFY(QFileInfo::exists(target.scene));
        copy.reset();
        QVERIFY(!QFileInfo::exists(target.scene));
        QVERIFY(!QFileInfo::exists(directory.filePath("target/widgets")));
        QCOMPARE(readFile(directory.filePath("target/pictures/shared.svg")), QByteArray("same"));
        QCOMPARE(readFile(source.scene), scene());
    }

    void rejectsAssetCollisionsAndRollsBackPartialPreparation()
    {
        QTemporaryDir directory;
        const UBDocumentPageCopy::Files source{directory.filePath("source/page000.svg"), {}};
        const UBDocumentPageCopy::Files target{directory.filePath("target/page000.svg"), {}};
        QVERIFY(writeFile(source.scene, scene()));
        QVERIFY(writeFile(directory.filePath("source/pictures/new.svg"), "new"));
        QVERIFY(writeFile(directory.filePath("source/pictures/collision.svg"), "source"));
        QVERIFY(writeFile(directory.filePath("target/pictures/collision.svg"), "existing"));
        QString error;
        QVERIFY(!UBDocumentPageCopy::prepare(source, target, {"pictures/new.svg", "pictures/collision.svg"}, documentNamespace, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!QFileInfo::exists(target.scene));
        QVERIFY(!QFileInfo::exists(directory.filePath("target/pictures/new.svg")));
        QCOMPARE(readFile(directory.filePath("target/pictures/collision.svg")), QByteArray("existing"));
    }

    void rejectsMalformedPagesAndNeverOverwritesAnExistingDestination()
    {
        QTemporaryDir directory;
        const UBDocumentPageCopy::Files source{directory.filePath("page000.svg"), {}};
        const UBDocumentPageCopy::Files target{directory.filePath("page001.svg"), {}};
        for (const auto& xml : {QByteArray("<svg>"), QByteArray("<svg/>"),
                               QByteArray(scene()).replace(item.toString().toUtf8(), "invalid")})
        {
            QVERIFY(writeFile(source.scene, xml));
            QString error;
            QVERIFY(!UBDocumentPageCopy::prepare(source, target, {}, documentNamespace, &error));
            QVERIFY(!error.isEmpty());
            QVERIFY(!QFileInfo::exists(target.scene));
        }
        QVERIFY(writeFile(source.scene, scene()));
        QVERIFY(writeFile(target.scene, "existing page"));
        QVERIFY(!UBDocumentPageCopy::prepare(source, target, {}, documentNamespace));
        QCOMPARE(readFile(target.scene), QByteArray("existing page"));
        QVERIFY(!UBDocumentPageCopy::prepare(source, {directory.filePath("page002.svg"), {}}, {"../outside"}, documentNamespace));
    }
};

QTEST_GUILESS_MAIN(UBDocumentPageCopyTest)
#include "UBDocumentPageCopyTest.moc"
