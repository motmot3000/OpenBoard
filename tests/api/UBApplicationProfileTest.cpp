/* Copyright (C) 2026 OpenBoard contributors. GPLv3 with the OpenSSL linking exception. */

#include <QDir>
#include <QFile>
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
    QString error;
    auto profile = UBApplicationProfile::createTemporary(&error);
    if (!profile)
        return EXIT_FAILURE;
    const QString root = profile->rootPath();
    int result;
    {
        QCoreApplication application(argc, argv);
        UBApplicationProfileTest test;
        result = QTest::qExec(&test, argc, argv);
    }
    profile.reset();
    if (QDir(root).exists())
        return EXIT_FAILURE;
    return result;
}

#include "UBApplicationProfileTest.moc"
