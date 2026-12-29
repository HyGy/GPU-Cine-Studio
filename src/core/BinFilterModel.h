#pragma once

#include <QSet>
#include <QSortFilterProxyModel>
#include <QStringList>

#include "BinSectionModel.h"

// A tab of the Project Bin (BinSectionModel) with only the rows that a filter
// leaves (BinFilter.qml says which). Changing them resets the model: Qt 6.4's
// TreeView loses rows when many come and go at once.
class BinFilterModel : public QSortFilterProxyModel
{
    Q_OBJECT
    Q_PROPERTY(BinSectionModel *tab READ tab WRITE setTab NOTIFY tabChanged)
    Q_PROPERTY(bool filtering READ filtering NOTIFY shownChanged)
public:
    explicit BinFilterModel(QObject *parent = nullptr) : QSortFilterProxyModel(parent) {}
    BinSectionModel *tab() const { return m_tab; }
    void setTab(BinSectionModel *tab);
    bool filtering() const { return m_filtering; }
    // The ids to show, the folders above them among them.
    Q_INVOKABLE void show(const QStringList &ids);
    Q_INVOKABLE void showAll();
    // Invalid when the item is not in this tab or filtered out.
    Q_INVOKABLE QModelIndex indexFromItemId(const QString &itemId) const;

signals:
    void tabChanged();
    void shownChanged();

protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override;

private:
    void set(bool filtering, const QSet<QString> &ids);
    BinSectionModel *m_tab = nullptr;
    bool m_filtering = false;
    QSet<QString> m_ids;
};
