/*
 * Copyright (C) 2015-2025 Département de l'Instruction Publique (DIP-SEM)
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


#include "UBTocSerializer.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>

static const QString VERSION{"version"};
static const QString PAGES("pages");

UBTocSerializer::UBTocSerializer(QString path)
    : mPath{path}
{
}

UBTocJsonSerializer::UBTocJsonSerializer(QString filename)
    : UBTocSerializer{filename}
{
}

bool UBTocJsonSerializer::load(QVersionNumber& version, QVector<QVariantMap>& toc,
                              QUuid& revision, int& nextPageId)
{
    if (!toc.isEmpty())
    {
        qWarning() << "Refused to load non-empty TOC";
        return false;
    }

    QFile file{mPath + "/toc.json"};

    if (!file.open(QFile::ReadOnly))
    {
        qDebug() << "Cannot load TOC: Cannot open file" << file.fileName();
        return false;
    }

    const auto json = file.readAll();
    if (file.error() != QFileDevice::NoError)
        return false;
    file.close();
    QJsonParseError error;
    const auto jsonDoc = QJsonDocument::fromJson(json, &error);

    if (error.error != QJsonParseError::NoError)
    {
        qWarning() << "Parse error reading TOC:" << error.errorString() << "at" << error.offset;
        return false;
    }

    if (!jsonDoc.isObject())
    {
        qWarning() << "Error reading TOC: JSON document is not an object";
        return false;
    }

    const auto document = jsonDoc.object();
    const auto loadedVersion = QVersionNumber::fromString(document.value(VERSION).toString());
    if (loadedVersion.isNull())
    {
        qWarning() << "Error reading TOC: missing or invalid version";
        return false;
    }

    const auto pages = jsonDoc.object().value(PAGES);

    if (!pages.isArray())
    {
        qWarning() << "Error reading TOC: pages is not an array";
        return false;
    }

    QVector<QVariantMap> loadedToc;
    loadedToc.reserve(pages.toArray().size());
    QSet<int> pageIds;
    QSet<QUuid> pageUuids;
    int loadedNextPageId = 0;

    for (const auto entry : pages.toArray())
    {
        if (!entry.isObject())
        {
            qWarning() << "Error reading TOC: JSON entry is not an object";
            return false;
        }

        const auto page = entry.toObject();
        const auto idValue = page.value("id");
        const auto id = idValue.toDouble(-1);
        if (!idValue.isDouble() || !std::isfinite(id) || id < 0 ||
            id >= std::numeric_limits<int>::max() || std::floor(id) != id || pageIds.contains(static_cast<int>(id)))
        {
            qWarning() << "Error reading TOC: invalid or duplicate storage page ID";
            return false;
        }
        const QUuid uuid(page.value("uuid").toString());
        if (page.contains("uuid") && (uuid.isNull() || pageUuids.contains(uuid)))
        {
            qWarning() << "Error reading TOC: invalid or duplicate page UUID";
            return false;
        }
        pageIds.insert(static_cast<int>(id));
        if (!uuid.isNull())
            pageUuids.insert(uuid);
        loadedNextPageId = std::max(loadedNextPageId, static_cast<int>(id) + 1);
        loadedToc.append(page.toVariantMap());
    }

    if (document.contains("nextPageId"))
    {
        const auto value = document.value("nextPageId");
        const double next = value.toDouble(-1);
        if (!value.isDouble() || !std::isfinite(next) || next < loadedNextPageId ||
            next > std::numeric_limits<int>::max() || std::floor(next) != next)
        {
            qWarning() << "Error reading TOC: invalid storage page ID watermark";
            return false;
        }
        loadedNextPageId = static_cast<int>(next);
    }
    const QUuid loadedRevision(document.value("revision").toString());
    if (document.contains("revision") && loadedRevision.isNull())
    {
        qWarning() << "Error reading TOC: invalid revision";
        return false;
    }

    version = loadedVersion;
    toc = std::move(loadedToc);
    revision = loadedRevision;
    nextPageId = loadedNextPageId;
    return true;
}

bool UBTocJsonSerializer::save(const QVersionNumber& version, const QVector<QVariantMap>& toc,
                              const QUuid& revision, int nextPageId)
{
    QJsonArray list;

    for (const auto& entry : toc)
    {
        list.append(QJsonObject::fromVariantMap(entry));
    }

    QJsonObject document;
    document[VERSION] = version.toString();
    document[PAGES] = list;
    document["revision"] = revision.toString(QUuid::WithoutBraces);
    document["nextPageId"] = nextPageId;

    QJsonDocument doc{document};
    auto json = doc.toJson(QJsonDocument::Indented);

    // reduce indentation to one space
    json.replace("    ", " ");

    QSaveFile file{mPath + "/toc.json"};

    if (!file.open(QFile::WriteOnly))
    {
        qWarning() << "Cannot save TOC: Cannot open file" << file.fileName();
        return false;
    }

    if (file.write(json) != json.size())
    {
        qWarning() << "Cannot save TOC:" << file.errorString();
        file.cancelWriting();
        return false;
    }
    if (!file.commit())
    {
        qWarning() << "Cannot commit TOC:" << file.errorString();
        return false;
    }
    return true;
}
