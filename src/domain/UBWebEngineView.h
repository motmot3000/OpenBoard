/*
 * Copyright (C) 2015-2022 Département de l'Instruction Publique (DIP-SEM)
 *
 * Copyright (C) 2013 Open Education Foundation
 *
 * Copyright (C) 2010-2013 Groupement d'Intérêt Public pour
 * l'Education Numérique en Afrique (GIP ENA)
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



#ifndef UBWEBENGINEVIEW_H
#define UBWEBENGINEVIEW_H

#include <QMargins>
#include <QPointer>
#include <QWebEngineView>

class QMainWindow;
class QResizeEvent;
class QUrl;

class UBWebEngineView : public QWebEngineView
{
    Q_OBJECT
public:
    explicit UBWebEngineView(QWidget *parent = nullptr);
    ~UBWebEngineView() override;

    /**
     * @brief Show a web page over an area of this view as the main frame of a child view.
     *
     * The child view has no OpenBoard API scripts or QWebChannel attached, and lets
     * websites sending X-Frame-Options or CSP frame-ancestors load cleanly. The caller
     * must validate that the URL is allowed before calling this method.
     *
     * @return false when the area does not intersect this view.
     */
    bool showWebPage(const QUrl& url, const QRect& area);

    /**
     * @brief Move and resize the web page shown by showWebPage() without reloading it.
     *
     * @return false when no overlay page is active or the area does not intersect this view.
     */
    bool setWebPageArea(const QRect& area);

    /**
     * @brief Hide and delete the child web page view created by showWebPage(), if any.
     */
    void hideWebPage();

public slots:
    void inspectPage();
    void closeInspector();

protected:
    void contextMenuEvent(QContextMenuEvent *event) override;
    QWebEngineView *createWindow(QWebEnginePage::WebWindowType type) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    QMainWindow* mInspectorWindow;
    QPointer<UBWebEngineView> mWebPageView;
    QMargins mWebPageMargins;
};

#endif // UBWEBENGINEVIEW_H
