#include "dialog_manage_groups.h"
#include "ui/DialogPolish.hpp"
#include "ui_dialog_manage_groups.h"

#include "db/Database.hpp"
#include "sub/GroupUpdater.hpp"
#include "main/GuiUtils.hpp"
#include "ui/widget/GroupItem.h"
#include "ui/edit/dialog_edit_group.h"

#include <QInputDialog>
#include <QListWidgetItem>
#include <QMessageBox>

#define AddGroupToListIfExist(_id)                       \
    auto __ent = NekoGui::profileManager->GetGroup(_id); \
    if (__ent != nullptr) {                              \
        auto wI = new QListWidgetItem();                 \
        auto w = new GroupItem(this, __ent, wI);         \
        wI->setData(114514, _id);                        \
        ui->listWidget->addItem(wI);                     \
        ui->listWidget->setItemWidget(wI, w);            \
    }

DialogManageGroups::DialogManageGroups(QWidget *parent) : QDialog(parent), ui(new Ui::DialogManageGroups) {
    ui->setupUi(this);
    GreenRhythm::polishDialog(this);

    reloadGroups();

    connect(ui->listWidget, &QListWidget::itemDoubleClicked, this, [=](QListWidgetItem *wI) {
        auto w = dynamic_cast<GroupItem *>(ui->listWidget->itemWidget(wI));
        if (w) emit w->edit_clicked();
    });
}

void DialogManageGroups::reloadGroups() {
    QMutexLocker locker(&NekoGui::profileManager->mutex);
    for (int i = 0; i < ui->listWidget->count(); ++i) {
        if (auto *w = qobject_cast<GroupItem *>(ui->listWidget->itemWidget(ui->listWidget->item(i))))
            w->item = nullptr;
    }
    ui->listWidget->clear();
    for (auto id: NekoGui::profileManager->groupsTabOrder) {
        AddGroupToListIfExist(id)
    }
}

DialogManageGroups::~DialogManageGroups() {
    delete ui;
}

void DialogManageGroups::on_add_clicked() {
    auto ent = NekoGui::ProfileManager::NewGroup();
    auto dialog = new DialogEditGroup(ent, this);
    int ret = dialog->exec();
    dialog->deleteLater();

    if (ret == QDialog::Accepted) {
        if (!NekoGui::profileManager->AddGroup(ent)) {
            QMessageBox::warning(this, tr("Группы"), tr("Не удалось сохранить группу."));
            return;
        }
        reloadGroups();
        MW_dialog_message(Dialog_DialogManageGroups, "refresh-1");
    }
}

void DialogManageGroups::on_update_all_clicked() {
    if (QMessageBox::question(this, tr("Confirmation"), tr("Update all subscriptions?")) == QMessageBox::StandardButton::Yes) {
        UI_update_all_groups();
    }
}
