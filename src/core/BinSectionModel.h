#pragma once

#include <QAbstractProxyModel>

class ProjectBinModel;

// One tab of the Project Bin: the rows below one top-level group of
// ProjectBinModel ("files" | "virtual" | "timelines"), with the group itself
// left out. Rows, columns and internal pointers are the source's own, only the
// root differs. Changing the section resets the model.
class BinSectionModel : public QAbstractProxyModel
{
    Q_OBJECT
    Q_PROPERTY(ProjectBinModel* bin READ bin WRITE setBin NOTIFY binChanged)
    Q_PROPERTY(QString section READ section WRITE setSection NOTIFY sectionChanged)

public:
    explicit BinSectionModel(QObject *parent = nullptr);

    ProjectBinModel *bin() const { return m_bin; }
    void setBin(ProjectBinModel *bin);
    QString section() const { return m_section; }
    void setSection(const QString &section);

    // Invalid when the item is not in this section.
    Q_INVOKABLE QModelIndex indexFromItemId(const QString &itemId) const;

    QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    bool hasChildren(const QModelIndex &parent = QModelIndex()) const override;
    QModelIndex mapToSource(const QModelIndex &proxyIndex) const override;
    QModelIndex mapFromSource(const QModelIndex &sourceIndex) const override;

signals:
    void binChanged();
    void sectionChanged();

private:
    QModelIndex rootIndex() const;
    // Is `sourceParent` the group itself or below it?
    bool holds(const QModelIndex &sourceParent) const;

    ProjectBinModel *m_bin = nullptr;
    QString m_section = QStringLiteral("files");
};
