#include "BinSectionModel.h"
#include "ProjectBinModel.h"

BinSectionModel::BinSectionModel(QObject *parent) : QAbstractProxyModel(parent) {}

void BinSectionModel::setBin(ProjectBinModel *bin)
{
    if (m_bin == bin) return;
    beginResetModel();
    if (m_bin) m_bin->disconnect(this);
    m_bin = bin;
    setSourceModel(bin);
    if (bin) {
        using M = QAbstractItemModel;
        connect(bin, &M::rowsAboutToBeInserted, this, [this](const QModelIndex &p, int first, int last) {
            if (holds(p)) beginInsertRows(mapFromSource(p), first, last);
        });
        connect(bin, &M::rowsInserted, this, [this](const QModelIndex &p) { if (holds(p)) endInsertRows(); });
        connect(bin, &M::rowsAboutToBeRemoved, this, [this](const QModelIndex &p, int first, int last) {
            if (holds(p)) beginRemoveRows(mapFromSource(p), first, last);
        });
        connect(bin, &M::rowsRemoved, this, [this](const QModelIndex &p) { if (holds(p)) endRemoveRows(); });
        connect(bin, &M::dataChanged, this, [this](const QModelIndex &a, const QModelIndex &b, const QList<int> &roles) {
            const QModelIndex from = mapFromSource(a), to = mapFromSource(b);
            if (from.isValid() && to.isValid()) emit dataChanged(from, to, roles);
        });
        connect(bin, &M::modelAboutToBeReset, this, [this] { beginResetModel(); });
        connect(bin, &M::modelReset, this, [this] { endResetModel(); });
    }
    endResetModel();
    emit binChanged();
}

void BinSectionModel::setSection(const QString &section)
{
    if (m_section == section) return;
    beginResetModel();
    m_section = section;
    endResetModel();
    emit sectionChanged();
}

QModelIndex BinSectionModel::rootIndex() const
{
    return m_bin ? m_bin->sectionRoot(m_section) : QModelIndex();
}

bool BinSectionModel::holds(const QModelIndex &sourceParent) const
{
    const QModelIndex root = rootIndex();
    if (!root.isValid()) return false;
    for (QModelIndex i = sourceParent; i.isValid(); i = i.parent())
        if (i == root) return true;
    return false;
}

QModelIndex BinSectionModel::indexFromItemId(const QString &itemId) const
{
    return m_bin ? mapFromSource(m_bin->indexFromItemId(itemId)) : QModelIndex();
}

QModelIndex BinSectionModel::mapToSource(const QModelIndex &proxyIndex) const
{
    if (!m_bin) return {};
    if (!proxyIndex.isValid()) return rootIndex();
    return createSourceIndex(proxyIndex.row(), proxyIndex.column(), proxyIndex.internalPointer());
}

QModelIndex BinSectionModel::mapFromSource(const QModelIndex &sourceIndex) const
{
    // the group itself is this model's (invalid) root
    if (!sourceIndex.isValid() || !holds(sourceIndex.parent())) return {};
    return createIndex(sourceIndex.row(), sourceIndex.column(), sourceIndex.internalPointer());
}

QModelIndex BinSectionModel::index(int row, int column, const QModelIndex &parent) const
{
    if (!m_bin) return {};
    const QModelIndex root = mapToSource(parent);
    const QModelIndex src = root.isValid() ? m_bin->index(row, column, root) : QModelIndex();
    return src.isValid() ? createIndex(row, column, src.internalPointer()) : QModelIndex();
}

QModelIndex BinSectionModel::parent(const QModelIndex &child) const
{
    return child.isValid() && m_bin ? mapFromSource(mapToSource(child).parent()) : QModelIndex();
}

int BinSectionModel::rowCount(const QModelIndex &parent) const
{
    const QModelIndex src = mapToSource(parent);
    return src.isValid() ? m_bin->rowCount(src) : 0;
}

int BinSectionModel::columnCount(const QModelIndex &) const { return 1; }

bool BinSectionModel::hasChildren(const QModelIndex &parent) const { return rowCount(parent) > 0; }
