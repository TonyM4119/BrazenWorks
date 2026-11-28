// SPDX-License-Identifier: AGPL-3.0-or-later
// PureCAD: a design's views (Preferences › Layout › Design tabs): the model,
// the drawings opened in it, the Render workspace and the saved views, as
// tabs (or one switcher) over the 3D view.
//   - Show the design view switcher: the row is shown at all.
//   - Show one tab with a view switcher: a drop-down list instead of tabs.
//   - Open drawing sheets in a sub-tab / Open Render and Animate in a
//     sub-tab: those views get tabs of their own.
//   - Show view states in tabs: the design's saved views as tabs too.
//   - Focus views when switching workspaces: the current tab follows the
//     workspace shown (Design, a drawing, Render); off, it follows clicks.
//   - Reuse a view of the same sheet, sketch or workspace: a drawing opened
//     again selects its tab; off, each opening adds one.
//   - Reopen a design's views next time it opens: the tabs are kept by the
//     design's file and listed again when it is opened.
#include "MainWindow.hpp"

#include <QComboBox>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QSettings>
#include <QSignalBlocker>
#include <QTabBar>
#include <QtLogging>

#include "OcctViewer.hpp"
#include "drawings/DrawingWorkspace.hpp"
#include "framework/Theme.hpp"
#include "render/RenderWorkspace.hpp"

namespace mitcad {

namespace {

bool layoutFlag(const char* key, bool otherwise) {
  return QSettings().value(QStringLiteral("layout/") + QLatin1String(key), otherwise).toBool();
}

QString drawingNameIn(const QJsonArray& drawings, const QString& uid) {
  for (const QJsonValue& value : drawings) {
    const QJsonObject drawing = value.toObject();
    if (drawing.value(QStringLiteral("uid")).toString() == uid) {
      return drawing.value(QStringLiteral("name")).toString();
    }
  }
  return uid;
}

} // namespace

QString MainWindow::currentViewKey() const {
  if (m_renderWorkspace != nullptr && m_renderWorkspace->isOpen()) return QStringLiteral("render");
  if (drawingOpen()) return QStringLiteral("drawing:") + m_drawingWorkspace->drawing();
  return QStringLiteral("model");
}

void MainWindow::noteViewOpened() {
  const QString key = currentViewKey();
  if (key.startsWith(QStringLiteral("drawing:"))) {
    const bool reuse = layoutFlag("reuseViews", true);
    if (!reuse || !m_viewTabKeys.contains(key)) m_viewTabKeys << key;
  } else if (key == QStringLiteral("render") && !m_viewTabKeys.contains(key)) {
    m_viewTabKeys << key;
  }
  if (!m_filePath.isEmpty() && layoutFlag("reopenViews", false)) {
    QSettings().setValue(QStringLiteral("views/") + QFileInfo(m_filePath).absoluteFilePath(), m_viewTabKeys);
  }
  updateViewTabs();
}

void MainWindow::restoreViewTabs() {
  m_viewTabKeys.clear();
  if (!m_filePath.isEmpty() && layoutFlag("reopenViews", false)) {
    m_viewTabKeys = QSettings().value(QStringLiteral("views/") + QFileInfo(m_filePath).absoluteFilePath()).toStringList();
  }
  updateViewTabs();
}

void MainWindow::updateViewTabs() {
  if (m_viewer == nullptr) return;
  const bool shown = layoutFlag("showViewSwitcher", false);
  if (!shown) {
    if (m_viewTabBar != nullptr) m_viewTabBar->hide();
    if (m_viewSwitcher != nullptr) m_viewSwitcher->hide();
    return;
  }
  // The rows: the model, then the opened views as the preferences let them
  // have tabs, then the saved views.
  QStringList keys{QStringLiteral("model")};
  QStringList names{tr("Model")};
  for (const QString& key : std::as_const(m_viewTabKeys)) {
    if (key.startsWith(QStringLiteral("drawing:")) && layoutFlag("sheetsInSubTab", true)) {
      keys << key;
      names << drawingNameIn(m_snapshot.drawings, key.mid(8));
    } else if (key == QStringLiteral("render") && layoutFlag("renderInSubTab", true)) {
      keys << key;
      names << tr("Render");
    }
  }
  if (layoutFlag("viewStatesInTabs", true)) {
    for (const QJsonValue& value : std::as_const(m_snapshot.namedViews)) {
      const QString name = value.toObject().value(QStringLiteral("name")).toString();
      if (!name.isEmpty() && name != QStringLiteral("Home")) {
        keys << QStringLiteral("view:") + name;
        names << name;
      }
    }
  }
  const QString current = currentViewKey();
  int at = std::max(0, static_cast<int>(keys.indexOf(current)));
  const bool follow = layoutFlag("focusViewsOnWorkspace", true);
  const bool oneTab = layoutFlag("viewSwitcherTab", true);
  const auto chosen = [this](const QString& key) {
    if (key == QStringLiteral("model")) {
      leaveDrawing();
      setRenderWorkspace(false);
    } else if (key == QStringLiteral("render")) {
      leaveDrawing();
      setRenderWorkspace(true);
    } else if (key.startsWith(QStringLiteral("drawing:"))) {
      setRenderWorkspace(false);
      openDrawing(key.mid(8));
    } else if (key.startsWith(QStringLiteral("view:"))) {
      showNamedView(key.mid(5));
    }
    qDebug().noquote() << QStringLiteral("View tab chosen: %1").arg(key);
  };
  if (oneTab) {
    if (m_viewTabBar != nullptr) m_viewTabBar->hide();
    if (m_viewSwitcher == nullptr) {
      m_viewSwitcher = new QComboBox(m_viewer);
      m_viewSwitcher->setObjectName(QStringLiteral("viewSwitcher"));
      connect(m_viewSwitcher, &QComboBox::activated, this, [this, chosen](int index) {
        chosen(m_viewSwitcher->itemData(index).toString());
      });
    }
    const QSignalBlocker quiet(m_viewSwitcher);
    const int before = m_viewSwitcher->currentIndex();
    m_viewSwitcher->clear();
    for (int i = 0; i < keys.size(); ++i) m_viewSwitcher->addItem(names.at(i), keys.at(i));
    m_viewSwitcher->setCurrentIndex(follow || before < 0 || before >= keys.size() ? at : before);
    m_viewSwitcher->adjustSize();
    m_viewSwitcher->move((m_viewer->width() - m_viewSwitcher->width()) / 2, m_viewer->overlayInsets().top() + 12);
    m_viewSwitcher->show();
    m_viewSwitcher->raise();
    return;
  }
  if (m_viewSwitcher != nullptr) m_viewSwitcher->hide();
  if (m_viewTabBar == nullptr) {
    m_viewTabBar = new QTabBar(m_viewer);
    m_viewTabBar->setObjectName(QStringLiteral("viewTabs"));
    m_viewTabBar->setDocumentMode(true);
    m_viewTabBar->setExpanding(false);
    connect(m_viewTabBar, &QTabBar::tabBarClicked, this, [this, chosen](int index) {
      if (index >= 0) chosen(m_viewTabBar->tabData(index).toString());
    });
  }
  const QSignalBlocker quiet(m_viewTabBar);
  const int before = m_viewTabBar->currentIndex();
  while (m_viewTabBar->count() > 0) m_viewTabBar->removeTab(0);
  for (int i = 0; i < keys.size(); ++i) {
    m_viewTabBar->addTab(names.at(i));
    m_viewTabBar->setTabData(i, keys.at(i));
  }
  m_viewTabBar->setCurrentIndex(follow || before < 0 || before >= keys.size() ? at : before);
  const bool dark = isDarkTheme();
  m_viewTabBar->setStyleSheet(QStringLiteral("QTabBar#viewTabs { background: %1; border: 1px solid %2; border-radius: 8px; }")
                                  .arg(dark ? QStringLiteral("#2a313b") : QStringLiteral("#ffffff"),
                                       dark ? QStringLiteral("#46505e") : QStringLiteral("#c9d0da")));
  m_viewTabBar->adjustSize();
  m_viewTabBar->move((m_viewer->width() - m_viewTabBar->width()) / 2, m_viewer->overlayInsets().top() + 12);
  m_viewTabBar->show();
  m_viewTabBar->raise();
}

} // namespace mitcad
