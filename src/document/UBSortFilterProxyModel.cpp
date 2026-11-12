#include "UBSortFilterProxyModel.h"
#include "UBDocumentController.h"

UBSortFilterProxyModel::UBSortFilterProxyModel():
    QSortFilterProxyModel()
{
    setDynamicSortFilter(false);
    setSortCaseSensitivity(Qt::CaseInsensitive);
    setRecursiveFilteringEnabled(true);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    setAutoAcceptChildRows(true);
#endif
}

bool UBSortFilterProxyModel::lessThan(const QModelIndex &left, const QModelIndex &right) const
{
    UBDocumentTreeModel *model = dynamic_cast<UBDocumentTreeModel*>(sourceModel());

    if(model){
        //if it's a top level folder
        //in other words : myDocuments, models and trash folder
        if(model->isToplevel(left) || model->isToplevel(right))
        {
            return false;
        }
    }

    return QSortFilterProxyModel::lessThan(left, right);
}

bool UBSortFilterProxyModel::filterAcceptsRow(int sourceRow,
                                              const QModelIndex &sourceParent) const
{
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    // Qt 5 has no autoAcceptChildRows property. Keep descendants of matching folders.
    for (QModelIndex ancestor = sourceParent; ancestor.isValid(); ancestor = ancestor.parent())
        if (QSortFilterProxyModel::filterAcceptsRow(ancestor.row(), ancestor.parent()))
            return true;
#endif
    return QSortFilterProxyModel::filterAcceptsRow(sourceRow, sourceParent);
}
