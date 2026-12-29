#include "BinFilterModel.h"
#include "ProjectBinModel.h"

void BinFilterModel::setTab(BinSectionModel *tab)
{
    if (tab == m_tab) return;
    m_tab = tab;
    setSourceModel(tab);
    emit tabChanged();
}

void BinFilterModel::show(const QStringList &ids) { set(true, QSet<QString>(ids.begin(), ids.end())); }
void BinFilterModel::showAll() { set(false, {}); }

void BinFilterModel::set(bool filtering, const QSet<QString> &ids)
{
    if (filtering == m_filtering && ids == m_ids) return;
    m_filtering = filtering;
    m_ids = ids;
    emit shownChanged();        // (the view still has its place)
    setSourceModel(nullptr);
    setSourceModel(m_tab);
}

QModelIndex BinFilterModel::indexFromItemId(const QString &itemId) const
{
    return m_tab && sourceModel() ? mapFromSource(m_tab->indexFromItemId(itemId)) : QModelIndex();
}

bool BinFilterModel::filterAcceptsRow(int row, const QModelIndex &parent) const
{
    return !m_filtering || m_ids.contains(sourceModel()->index(row, 0, parent).data(ProjectBinModel::IdRole).toString());
}
