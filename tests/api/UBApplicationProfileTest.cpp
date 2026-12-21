/* Copyright (C) 2026 OpenBoard contributors. GPLv3 with the OpenSSL linking exception. */

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QSettings>
#include <QtTest>

#include "core/UBApplicationProfile.h"

class UBApplicationProfileTest : public QObject
{
    Q_OBJECT

private slots:
    void rejectsLateProfileCreation()
    {
        QString error;
        QVERIFY(!UBApplicationProfile::createTemporary(&error));
        QVERIFY(!error.isEmpty());
    }

    void recoversOnlyAbandonedProfiles()
    {
        const QString root = UBApplicationProfile::current()->rootPath();
        QTemporaryDir unrelated(QDir::tempPath() + "/OpenBoard-api-XXXXXX");
        QVERIFY(unrelated.isValid());
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {"--abandon-profile"});
        QVERIFY(child.waitForFinished());
        QCOMPARE(child.exitCode(), 0);
        const QString abandoned = QString::fromUtf8(child.readAllStandardOutput()).trimmed();
        QVERIFY(!abandoned.isEmpty() && QDir(abandoned).exists());
        child.start(QCoreApplication::applicationFilePath(), {"--clean-profile"});
        QVERIFY(child.waitForFinished());
        QCOMPARE(child.exitCode(), 0);
        QVERIFY(!QDir(abandoned).exists());
        QVERIFY(QDir(root).exists());
        QVERIFY(QDir(unrelated.path()).exists());
    }

    void isolatesSettingsAndRetainsInstalledDefaults()
    {
        const auto* profile = UBApplicationProfile::current();
        QVERIFY(profile);
        QString error;
        QVERIFY(profile->prepareSettings(profile->path("missing.config"), &error).isEmpty());
        QVERIFY(!error.isEmpty());

        const QString source = profile->path("defaults.config");
        {
            QSettings defaults(source, QSettings::IniFormat);
            defaults.setValue("App/DataDirectory", "/personal/data");
            defaults.setValue("App/UserImageDirectory", "/personal/images");
            defaults.setValue("App/UserInteractiveContentDirectory", "/personal/content");
            defaults.setValue("App/UserInteractiveFavoritesDirectory", "/personal/favorites");
            defaults.setValue("Unrelated/Value", "preserved");
            defaults.sync();
            QCOMPARE(defaults.status(), QSettings::NoError);
        }
        QVERIFY(QFile::setPermissions(source, QFileDevice::ReadOwner));
        const QString isolated = profile->prepareSettings(source, &error);
        QVERIFY2(!isolated.isEmpty(), qPrintable(error));
        QVERIFY(isolated != source);
        QSettings settings(isolated, QSettings::IniFormat);
        QCOMPARE(settings.value("App/DataDirectory").toString(), profile->path("data"));
        QCOMPARE(settings.value("App/UserImageDirectory").toString(), profile->path("images"));
        QCOMPARE(settings.value("App/UserVideoDirectory").toString(), profile->path("videos"));
        QCOMPARE(settings.value("App/UserAudioDirectory").toString(), profile->path("audio"));
        for (const auto& key : {"App/UserInteractiveContentDirectory", "App/UserInteractiveFavoritesDirectory"})
        {
            const QDir directory(settings.value(key).toString());
            QVERIFY(directory.exists());
            QVERIFY(directory.canonicalPath().startsWith(QDir(profile->rootPath()).canonicalPath() + '/'));
        }
        QCOMPARE(settings.value("Podcast/RecordingDirectory").toString(), profile->path("recordings"));
        QVERIFY(settings.value("Web/PrivateBrowsing").toBool());
        QVERIFY(!settings.value("App/EnableAutomaticSoftwareUpdates").toBool());
        QCOMPARE(settings.value("Unrelated/Value").toString(), QString("preserved"));
        settings.setValue("Unrelated/Value", "changed in test");
        settings.sync();
        QCOMPARE(settings.status(), QSettings::NoError);
        QSettings original(source, QSettings::IniFormat);
        QCOMPARE(original.value("Unrelated/Value").toString(), QString("preserved"));
        QCOMPARE(profile->prepareSettings(source, &error), isolated);
    }
};

int main(int argc, char** argv)
{
    // Only the two child processes should see the parent's test profiles.
    // Another smoke run could otherwise reclaim the abandoned one first.
    const bool abandon = argc == 2 && QByteArray(argv[1]) == "--abandon-profile";
    const bool clean = argc == 2 && QByteArray(argv[1]) == "--clean-profile";
    std::unique_ptr<QTemporaryDir> sandbox;
    if (!abandon && !clean)
    {
        sandbox = std::make_unique<QTemporaryDir>();
        if (!sandbox->isValid())
        {
            return EXIT_FAILURE;
        }
        const auto path = QFile::encodeName(sandbox->path());
        if (!qputenv("TMPDIR", path) || !qputenv("TEMP", path) || !qputenv("TMP", path))
        {
            return EXIT_FAILURE;
        }
    }
    QString error;
    auto profile = UBApplicationProfile::createTemporary(&error);
    if (!profile)
    {
        return EXIT_FAILURE;
    }
    const QString root = profile->rootPath();
    if (abandon)
    {
        QTextStream(stdout) << root << '\n';
        std::_Exit(EXIT_SUCCESS);
    }
    if (clean)
    {
        return EXIT_SUCCESS;
    }
    int result;
    {
        QCoreApplication application(argc, argv);
        UBApplicationProfileTest test;
        result = QTest::qExec(&test, argc, argv);
    }
    profile.reset();
    if (QDir(root).exists())
    {
        return EXIT_FAILURE;
    }
    return result;
}

#include "UBApplicationProfileTest.moc"
