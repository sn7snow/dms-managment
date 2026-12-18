// SPDX-License-Identifier: GPL-3.0-or-later
#include "main_window_internal.h"

#include <QPointer>

void MainWindow::showGroupManagement() {
    if (token_.isEmpty() || !is_admin_) return;

    QDialog dialog(this);
    dialog.setWindowTitle(tr("组管理"));
    dialog.resize(640, 400);
    auto* layout = new QVBoxLayout(&dialog);
    auto* table = new QTableWidget(&dialog);
    table->setColumnCount(4);
    table->setHorizontalHeaderLabels(
        {tr("ID"), tr("组名"), tr("用户数"), tr("权限规则")});
    table->setColumnHidden(0, true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setColumnWidth(1, 260);
    table->setColumnWidth(2, 100);
    layout->addWidget(table);

    auto* button_row = new QHBoxLayout;
    auto* refresh_button = new QPushButton(tr("刷新"), &dialog);
    auto* create_button = new QPushButton(tr("新增组"), &dialog);
    auto* rename_button = new QPushButton(tr("改名"), &dialog);
    auto* delete_button = new QPushButton(tr("删除组"), &dialog);
    auto* close_button = new QPushButton(tr("关闭"), &dialog);
    button_row->addWidget(refresh_button);
    button_row->addWidget(create_button);
    button_row->addWidget(rename_button);
    button_row->addWidget(delete_button);
    button_row->addStretch();
    button_row->addWidget(close_button);
    layout->addLayout(button_row);

    QPointer<QDialog> dialog_guard(&dialog);
    QPointer<QTableWidget> table_guard(table);
    const QString request_token = token_;
    const auto selected_id = [table_guard]() -> qint64 {
        if (!table_guard) return 0;
        const int row = table_guard->currentRow();
        return row < 0 || table_guard->item(row, 0) == nullptr
                   ? 0
                   : table_guard->item(row, 0)->data(Qt::UserRole).toLongLong();
    };
    const auto update_selection_actions =
        [selected_id, rename_button, delete_button, table_guard] {
            const int row = table_guard ? table_guard->currentRow() : -1;
            const bool selected = selected_id() > 0;
            if (rename_button != nullptr) rename_button->setEnabled(selected);
            bool deletable = selected;
            if (deletable && table_guard->item(row, 2) != nullptr) {
                deletable =
                    table_guard->item(row, 2)->data(Qt::UserRole).toLongLong() ==
                        0 &&
                    table_guard->item(row, 3) != nullptr &&
                    table_guard->item(row, 3)->data(Qt::UserRole).toBool() ==
                        false;
            } else {
                deletable = false;
            }
            if (delete_button != nullptr) delete_button->setEnabled(deletable);
        };
    QObject::connect(table, &QTableWidget::itemSelectionChanged,
                     &dialog, update_selection_actions);

    auto refresh_list = std::make_shared<std::function<void()>>();
    *refresh_list = [this, dialog_guard, table_guard, request_token,
                     update_selection_actions] {
        if (!dialog_guard || !table_guard) return;
        if (token_ != request_token) {
            dialog_guard->reject();
            return;
        }
        sendRequest(
            MethodName("GET"), apiUrl("/api/admin/group-management"), {}, {},
            [this, dialog_guard, table_guard, request_token,
             update_selection_actions](QNetworkReply* reply) {
                if (!dialog_guard || !table_guard) return;
                if (token_ != request_token) {
                    dialog_guard->reject();
                    return;
                }
                if (reply->error() != QNetworkReply::NoError) {
                    showReplyError(reply, tr("读取用户组"));
                    return;
                }
                const auto document =
                    QJsonDocument::fromJson(reply->readAll());
                if (!document.isObject() ||
                    !document.object().value("groups").isArray()) {
                    QMessageBox::warning(
                        dialog_guard, tr("组管理"),
                        tr("服务器返回的用户组数据格式无效。"));
                    return;
                }
                table_guard->setRowCount(0);
                for (const auto& value :
                     document.object().value("groups").toArray()) {
                    if (!value.isObject()) continue;
                    const auto group = value.toObject();
                    const auto id = group.value("id").toInteger();
                    const auto name = group.value("name").toString();
                    const auto members =
                        group.value("member_count").toInteger(-1);
                    if (id <= 0 || name.isEmpty() || members < 0 ||
                        !group.value("has_acl").isBool()) {
                        QMessageBox::warning(
                            dialog_guard, tr("组管理"),
                            tr("服务器返回了无效的用户组记录。"));
                        return;
                    }
                    const int row = table_guard->rowCount();
                    table_guard->insertRow(row);
                    auto* id_item = new QTableWidgetItem;
                    id_item->setData(Qt::UserRole, id);
                    table_guard->setItem(row, 0, id_item);
                    table_guard->setItem(
                        row, 1, new QTableWidgetItem(name));
                    auto* member_item =
                        new QTableWidgetItem(QString::number(members));
                    member_item->setData(Qt::UserRole, members);
                    table_guard->setItem(row, 2, member_item);
                    const bool has_acl =
                        group.value("has_acl").toBool();
                    auto* acl_item = new QTableWidgetItem(
                        has_acl ? tr("有") : tr("无"));
                    acl_item->setData(Qt::UserRole, has_acl);
                    table_guard->setItem(row, 3, acl_item);
                }
                table_guard->resizeRowsToContents();
                update_selection_actions();
            });
    };

    QObject::connect(refresh_button, &QPushButton::clicked,
                     &dialog, [refresh_list] {
        if (*refresh_list) (*refresh_list)();
    });
    QObject::connect(create_button, &QPushButton::clicked, &dialog,
                     [this, dialog_guard, request_token, refresh_list] {
        bool accepted = false;
        const auto name = QInputDialog::getText(
            dialog_guard, tr("新增组"), tr("组名："), QLineEdit::Normal,
            {}, &accepted).trimmed();
        if (!accepted || name.isEmpty() || token_ != request_token) return;
        const QJsonObject body{{"name", name}};
        sendRequest(
            MethodName("POST"), apiUrl("/api/admin/groups"),
            QJsonDocument(body).toJson(QJsonDocument::Compact),
            "application/json",
            [this, dialog_guard, request_token,
             refresh_list](QNetworkReply* reply) {
                if (!dialog_guard) return;
                if (token_ != request_token) {
                    dialog_guard->reject();
                    return;
                }
                if (reply->error() != QNetworkReply::NoError) {
                    showReplyError(reply, tr("新增组"));
                    return;
                }
                if (*refresh_list) (*refresh_list)();
            });
    });
    QObject::connect(rename_button, &QPushButton::clicked, &dialog,
                     [this, dialog_guard, table_guard, request_token,
                      selected_id, refresh_list] {
        if (!dialog_guard || !table_guard) return;
        const int row = table_guard->currentRow();
        const auto id = selected_id();
        if (row < 0 || id <= 0) return;
        const auto old_name = table_guard->item(row, 1)->text();
        bool accepted = false;
        const auto name = QInputDialog::getText(
            dialog_guard, tr("重命名组"), tr("新组名："),
            QLineEdit::Normal, old_name, &accepted).trimmed();
        if (!accepted || name.isEmpty() || name == old_name ||
            token_ != request_token) {
            return;
        }
        if (QMessageBox::question(
                dialog_guard, tr("重命名组"),
                tr("组成员关系会保留；权限表中精确匹配的组名也会同步修改。"
                   "确定将“%1”改为“%2”吗？")
                    .arg(old_name, name),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        const QJsonObject body{{"name", name}};
        sendRequest(
            MethodName("PUT"),
            apiUrl("/api/admin/groups/" + QString::number(id)),
            QJsonDocument(body).toJson(QJsonDocument::Compact),
            "application/json",
            [this, dialog_guard, request_token,
             refresh_list](QNetworkReply* reply) {
                if (!dialog_guard) return;
                if (token_ != request_token) {
                    dialog_guard->reject();
                    return;
                }
                if (reply->error() != QNetworkReply::NoError) {
                    showReplyError(reply, tr("重命名组"));
                    return;
                }
                if (*refresh_list) (*refresh_list)();
            });
    });
    QObject::connect(delete_button, &QPushButton::clicked, &dialog,
                     [this, dialog_guard, table_guard, request_token,
                      selected_id, refresh_list] {
        if (!dialog_guard || !table_guard) return;
        const int row = table_guard->currentRow();
        const auto id = selected_id();
        if (row < 0 || id <= 0 ||
            table_guard->item(row, 2)->data(Qt::UserRole).toLongLong() != 0 ||
            table_guard->item(row, 3)->data(Qt::UserRole).toBool()) {
            return;
        }
        const auto name = table_guard->item(row, 1)->text();
        if (QMessageBox::question(
                dialog_guard, tr("删除组"),
                tr("确定删除未被用户和权限规则使用的组“%1”吗？")
                    .arg(name),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No) != QMessageBox::Yes ||
            token_ != request_token) {
            return;
        }
        sendRequest(
            MethodName("DELETE"),
            apiUrl("/api/admin/groups/" + QString::number(id)), {}, {},
            [this, dialog_guard, request_token,
             refresh_list](QNetworkReply* reply) {
                if (!dialog_guard) return;
                if (token_ != request_token) {
                    dialog_guard->reject();
                    return;
                }
                if (reply->error() != QNetworkReply::NoError) {
                    showReplyError(reply, tr("删除组"));
                    return;
                }
                if (*refresh_list) (*refresh_list)();
            });
    });
    QObject::connect(close_button, &QPushButton::clicked,
                     &dialog, &QDialog::accept);

    if (*refresh_list) (*refresh_list)();
    dialog.exec();
}
