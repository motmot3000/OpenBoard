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

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>
#include <cstdlib>

#include "document/UBDocumentPageRemoval.h"

namespace
{
bool write(const QString& path, const QByteArray& content)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(content) == content.size() && file.flush();
}

QByteArray read(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

QStringList journals(const QString& path)
{
    return QDir(path).entryList({".page-removal-*"}, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
}
}

class UBDocumentPageRemovalTest : public QObject
{
    Q_OBJECT

private slots:
    void rollsBackOrCommitsTheCompleteFileSet()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(write(directory.filePath("page000.svg"), "original"));
        QVERIFY(write(directory.filePath("page000.thumbnail.jpg"), "thumbnail"));
        QVERIFY(write(directory.filePath("page001.svg"), "unrelated"));
        const QStringList files{"page000.svg", "page000.thumbnail.jpg"};
        {
            auto removal = UBDocumentPageRemoval::prepare(directory.path(), files);
            QVERIFY(removal);
            QVERIFY(!QFileInfo::exists(directory.filePath(files.first())));
            QCOMPARE(journals(directory.path()).size(), 1);
        }
        QCOMPARE(read(directory.filePath(files.first())), QByteArray("original"));
        QCOMPARE(read(directory.filePath(files.last())), QByteArray("thumbnail"));
        QVERIFY(journals(directory.path()).isEmpty());
        auto removal = UBDocumentPageRemoval::prepare(directory.path(), files);
        QVERIFY(removal);
        removal->commit();
        removal.reset();
        QVERIFY(!QFileInfo::exists(directory.filePath(files.first())));
        QVERIFY(!QFileInfo::exists(directory.filePath(files.last())));
        QCOMPARE(read(directory.filePath("page001.svg")), QByteArray("unrelated"));
        QVERIFY(journals(directory.path()).isEmpty());
    }

    void validatesEveryFileBeforeStaging()
    {
        QTemporaryDir directory;
        QVERIFY(write(directory.filePath("page000.svg"), "original"));
        for (const QStringList files : {QStringList{}, QStringList{"page000.svg", "page999.svg"},
                                       QStringList{"page000.svg", "page000.svg"}, QStringList{"../page000.svg"}})
        {
            QString error;
            QVERIFY(!UBDocumentPageRemoval::prepare(directory.path(), files, &error));
            QVERIFY(!error.isEmpty());
            QCOMPARE(read(directory.filePath("page000.svg")), QByteArray("original"));
            QVERIFY(journals(directory.path()).isEmpty());
        }
    }

    void retainsBackupsWhenRollbackWouldOverwriteAnotherFile()
    {
        QTemporaryDir directory;
        QVERIFY(write(directory.filePath("page000.svg"), "original"));
        auto removal = UBDocumentPageRemoval::prepare(directory.path(), {"page000.svg"});
        QVERIFY(removal);
        QVERIFY(write(directory.filePath("page000.svg"), "concurrent file"));
        QVERIFY(!removal->rollback());
        removal.reset();
        QCOMPARE(read(directory.filePath("page000.svg")), QByteArray("concurrent file"));
        QCOMPARE(journals(directory.path()).size(), 1);
        QVERIFY(QFile::remove(directory.filePath("page000.svg")));
        QVERIFY(UBDocumentPageRemoval::recover(directory.path(), QSet<QString>{"page000.svg"}));
        QCOMPARE(read(directory.filePath("page000.svg")), QByteArray("original"));
        QVERIFY(journals(directory.path()).isEmpty());
    }

    void recoversAfterProcessTermination_data()
    {
        QTest::addColumn<int>("tocState");
        QTest::newRow("uncommitted") << 0;
        QTest::newRow("committed") << 1;
        QTest::newRow("missing-toc") << 2;
    }

    void recoversAfterProcessTermination()
    {
        QFETCH(int, tocState);
        QTemporaryDir directory;
        QVERIFY(write(directory.filePath("page000.svg"), "original"));
        QVERIFY(write(directory.filePath("page001.svg"), "retained"));
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {"--stage-removal", directory.path()});
        QVERIFY(child.waitForFinished(10000));
        QCOMPARE(child.exitCode(), 0);
        QCOMPARE(journals(directory.path()).size(), 1);
        QVERIFY(!QFileInfo::exists(directory.filePath("page000.svg")));
        std::optional<QSet<QString>> referenced;
        if (tocState != 2)
            referenced = tocState == 0 ? QSet<QString>{"page000.svg", "page001.svg"} : QSet<QString>{"page001.svg"};
        QString error;
        QVERIFY2(UBDocumentPageRemoval::recover(directory.path(), referenced, &error), qPrintable(error));
        QCOMPARE(QFileInfo::exists(directory.filePath("page000.svg")), tocState != 1);
        if (tocState != 1)
            QCOMPARE(read(directory.filePath("page000.svg")), QByteArray("original"));
        QCOMPARE(read(directory.filePath("page001.svg")), QByteArray("retained"));
        QVERIFY(journals(directory.path()).isEmpty());
        QVERIFY(UBDocumentPageRemoval::recover(directory.path(), referenced));
    }

    void rejectsMalformedRecoveryWithoutDeletingUnrelatedFiles()
    {
        QTemporaryDir directory;
        QVERIFY(write(directory.filePath("notes.txt"), "keep"));
        const QString path = directory.filePath(".page-removal-invalid");
        QVERIFY(QDir().mkdir(path));
        const QByteArray invalid = QJsonDocument(QJsonObject{{"version", 1}, {"files", QJsonArray{"../notes.txt"}}}).toJson();
        QVERIFY(write(path + "/transaction.json", invalid));
        QString error;
        QVERIFY(!UBDocumentPageRemoval::recover(directory.path(), std::nullopt, &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(read(directory.filePath("notes.txt")), QByteArray("keep"));
        QCOMPARE(read(path + "/transaction.json"), invalid);
    }
};

int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);
    if (application.arguments().size() == 3 && application.arguments().at(1) == "--stage-removal")
    {
        const auto removal = UBDocumentPageRemoval::prepare(application.arguments().at(2), {"page000.svg"});
        // Simulate termination between staging and TOC commit, without C++ cleanup.
        std::_Exit(removal ? EXIT_SUCCESS : EXIT_FAILURE);
    }
    UBDocumentPageRemovalTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "UBDocumentPageRemovalTest.moc"
