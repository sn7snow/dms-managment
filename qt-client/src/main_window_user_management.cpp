// SPDX-License-Identifier: GPL-3.0-or-later
#include "main_window_internal.h"

#include <QPointer>

#include <optional>

namespace {

struct AccountFormData {
    QJsonObject body;
    QString password;
};

std::optional<AccountFormData> EditAccountDialog(
    QWidget* parent, const QString& title, const QString& username,
    const QStringList& selected_groups, const QStringList& available_groups,
    bool admin, bool enabled, bool create) {
    QDialog dialog(parent);
    dialog.setWindowTitle(title);
    auto* layout = new QFormLayout(&dialog);
    auto* name_edit = new QLineEdit(username, &dialog);
    name_edit->setMaxLength(64);
    layout->addRow(QObject::tr("用户名"), name_edit);

    QLineEdit* password_edit = nullptr;
    if (create) {
        password_edit = new QLineEdit(&dialog);
        password_edit->setEchoMode(QLineEdit::Password);
        password_edit->setMaxLength(256);
        layout->addRow(QObject::tr("初始密码（至少 9 字节）"), password_edit);
    }

    auto* group_list = new QListWidget(&dialog);
    for (const auto& group : available_groups) {
        auto* item = new QListWidgetItem(group, group_list);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(selected_groups.contains(group)
                                ? Qt::Checked
                                : Qt::Unchecked);
    }
    group_list->setMinimumHeight(120);
    layout->addRow(QObject::tr("所属组"), group_list);

    auto* admin_check = new QCheckBox(QObject::tr("管理员"), &dialog);
    admin_check->setChecked(admin);
    layout->addRow(admin_check);
    auto* enabled_check = new QCheckBox(QObject::tr("启用账户"), &dialog);
    enabled_check->setChecked(enabled);
    layout->addRow(enabled_check);

    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted,
                     &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected,
                     &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return std::nullopt;

    const auto name = name_edit->text().trimmed();
    if (name.isEmpty()) {
        QMessageBox::warning(parent, title, QObject::tr("用户名不能为空。"));
        return std::nullopt;
    }
    QString password;
    if (create) {
        password = password_edit->text();
        if (password.toUtf8().size() < 9) {
            QMessageBox::warning(parent, title,
                                 QObject::tr("密码至少需要 9 字节。"));
            return std::nullopt;
        }
    }
    QJsonArray group_array;
    for (int index = 0; index < group_list->count(); ++index) {
        const auto* item = group_list->item(index);
        if (item->checkState() == Qt::Checked) {
            group_array.append(item->text());
        }
    }
    return AccountFormData{
        QJsonObject{{"username", name},
                    {"groups", group_array},
                    {"admin", admin_check->isChecked()},
                    {"enabled", enabled_check->isChecked()}},
        password};
}

std::optional<QString> PasswordDialog(QWidget* parent) {
    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("重置用户密码"));
    auto* layout = new QFormLayout(&dialog);
    auto* first = new QLineEdit(&dialog);
    auto* second = new QLineEdit(&dialog);
    first->setEchoMode(QLineEdit::Password);
    second->setEchoMode(QLineEdit::Password);
    first->setMaxLength(256);
    second->setMaxLength(256);
    layout->addRow(QObject::tr("新密码（至少 9 字节）"), first);
    layout->addRow(QObject::tr("再次输入"), second);
    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted,
                     &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected,
                     &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return std::nullopt;
    if (first->text() != second->text()) {
        QMessageBox::warning(parent, QObject::tr("重置用户密码"),
                             QObject::tr("两次输入的密码不一致。"));
        return std::nullopt;
    }
    if (first->text().toUtf8().size() < 9) {
        QMessageBox::warning(parent, QObject::tr("重置用户密码"),
                             QObject::tr("密码至少需要 9 字节。"));
        return std::nullopt;
    }
    return first->text();
}

}  // namespace

void MainWindow::showUserManagement() {
    if (token_.isEmpty() || !is_admin_) return;

    QDialog dialog(this);
    dialog.setWindowTitle(tr("用户管理"));
    dialog.resize(720, 440);
    auto* layout = new QVBoxLayout(&dialog);
    auto* table = new QTableWidget(&dialog);
    table->setColumnCount(5);
    table->setHorizontalHeaderLabels(
        {tr("ID"), tr("用户名"), tr("所属组"), tr("管理员"), tr("状态")});
    table->setColumnHidden(0, true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setColumnWidth(1, 180);
    table->setColumnWidth(2, 280);
    layout->addWidget(table);

    auto* button_row = new QHBoxLayout;
    auto* refresh_button = new QPushButton(tr("刷新列表"), &dialog);
    auto* create_button = new QPushButton(tr("新增用户"), &dialog);
    auto* edit_button = new QPushButton(tr("编辑/改组"), &dialog);
    auto* password_button = new QPushButton(tr("重置密码"), &dialog);
    auto* delete_button = new QPushButton(tr("删除用户"), &dialog);
    auto* close_button = new QPushButton(tr("关闭"), &dialog);
    button_row->addWidget(refresh_button);
    button_row->addWidget(create_button);
    button_row->addWidget(edit_button);
    button_row->addWidget(password_button);
    button_row->addWidget(delete_button);
    button_row->addStretch();
    button_row->addWidget(close_button);
    layout->addLayout(button_row);

    QPointer<QDialog> dialog_guard(&dialog);
    QPointer<QTableWidget> table_guard(table);
    auto available_groups = std::make_shared<QStringList>();
    const QString request_token = token_;
    const auto selected_id = [table_guard]() -> qint64 {
        if (!table_guard) return 0;
        const int row = table_guard->currentRow();
        if (row < 0 || table_guard->item(row, 0) == nullptr) return 0;
        return table_guard->item(row, 0)->data(Qt::UserRole).toLongLong();
    };
    const auto selected_username = [table_guard]() -> QString {
        if (!table_guard) return {};
        const int row = table_guard->currentRow();
        return row < 0 || table_guard->item(row, 1) == nullptr
                   ? QString{}
                   : table_guard->item(row, 1)->text();
    };
    const auto update_selection_actions =
        [this, selected_id, edit_button, password_button, delete_button] {
            const auto id = selected_id();
            const bool other_account = id > 0 && id != user_id_;
            if (edit_button != nullptr) edit_button->setEnabled(other_account);
            if (password_button != nullptr) {
                password_button->setEnabled(other_account);
            }
            if (delete_button != nullptr) {
                delete_button->setEnabled(other_account);
            }
        };
    QObject::connect(table, &QTableWidget::itemSelectionChanged,
                     &dialog, update_selection_actions);

    auto refresh_list = std::make_shared<std::function<void()>>();
    *refresh_list = [this, dialog_guard, table_guard, request_token,
                     available_groups, update_selection_actions,
                     refresh_list] {
        if (!dialog_guard || !table_guard) return;
        if (token_ != request_token) {
            dialog_guard->reject();
            return;
        }
        sendRequest(
            MethodName("GET"), apiUrl("/api/admin/groups"), {}, {},
            [this, dialog_guard, table_guard, request_token, available_groups,
             update_selection_actions](QNetworkReply* group_reply) {
                if (!dialog_guard || !table_guard) return;
                if (token_ != request_token) {
                    dialog_guard->reject();
                    return;
                }
                if (group_reply->error() != QNetworkReply::NoError) {
                    showReplyError(group_reply, tr("读取用户组"));
                    return;
                }
                const auto group_document =
                    QJsonDocument::fromJson(group_reply->readAll());
                if (!group_document.isObject() ||
                    !group_document.object().value("groups").isArray()) {
                    QMessageBox::warning(
                    dialog_guard, tr("用户管理"),
                        tr("服务器返回的用户组数据格式无效。"));
                    return;
                }
                available_groups->clear();
                for (const auto& group :
                     group_document.object().value("groups").toArray()) {
                    if (!group.isString()) {
                        QMessageBox::warning(
                        dialog_guard, tr("用户管理"),
                            tr("服务器返回了无效的用户组名称。"));
                        return;
                    }
                available_groups->push_back(group.toString());
                }
                sendRequest(
                    MethodName("GET"), apiUrl("/api/admin/users"), {}, {},
                [this, dialog_guard, table_guard, request_token,
                     update_selection_actions](QNetworkReply* users_reply) {
                    if (!dialog_guard || !table_guard) return;
                        if (token_ != request_token) {
                        dialog_guard->reject();
                            return;
                        }
                        if (users_reply->error() != QNetworkReply::NoError) {
                            showReplyError(users_reply, tr("读取用户列表"));
                            return;
                        }
                        const auto document =
                            QJsonDocument::fromJson(users_reply->readAll());
                        if (!document.isObject() ||
                            !document.object().value("users").isArray()) {
                            QMessageBox::warning(
                                dialog_guard, tr("用户管理"),
                                tr("服务器返回的用户列表格式无效。"));
                            return;
                        }
                        table_guard->setRowCount(0);
                        const auto users =
                            document.object().value("users").toArray();
                        for (const auto& value : users) {
                            if (!value.isObject()) continue;
                            const auto account = value.toObject();
                            const qint64 id =
                                account.value("id").toInteger();
                            const QString username =
                                account.value("username").toString();
                            const auto group_values =
                                account.value("groups").toArray();
                            QStringList groups;
                            for (const auto& group : group_values) {
                                if (group.isString()) {
                                    groups.push_back(group.toString());
                                }
                            }
                            const int row = table_guard->rowCount();
                            table_guard->insertRow(row);
                            auto* id_item = new QTableWidgetItem;
                            id_item->setData(Qt::UserRole,
                                             QVariant::fromValue(id));
                            table_guard->setItem(row, 0, id_item);
                            table_guard->setItem(
                                row, 1, new QTableWidgetItem(username));
                            auto* groups_item = new QTableWidgetItem(
                                groups.join(", "));
                            groups_item->setData(Qt::UserRole, groups);
                            table_guard->setItem(row, 2, groups_item);
                            const bool admin =
                                account.value("admin").toBool(false);
                            const bool enabled =
                                account.value("enabled").toBool(false);
                            table_guard->setItem(
                                row, 3,
                                new QTableWidgetItem(admin ? tr("是") : tr("否")));
                            table_guard->setItem(
                                row, 4,
                                new QTableWidgetItem(enabled ? tr("启用")
                                                             : tr("停用")));
                        }
                        table_guard->resizeRowsToContents();
                        update_selection_actions();
                    });
            });
    };

    QObject::connect(refresh_button, &QPushButton::clicked,
                     &dialog, [refresh_list] {
        if (*refresh_list) (*refresh_list)();
    });
    QObject::connect(create_button, &QPushButton::clicked, &dialog,
                     [this, dialog_guard, available_groups, request_token,
                      refresh_list] {
        const auto form = EditAccountDialog(
            dialog_guard, tr("新增用户"), {}, {}, *available_groups, false, true,
            true);
        if (!form || token_ != request_token) return;
        auto body = form->body;
        body.insert("password", form->password);
        sendRequest(
            MethodName("POST"), apiUrl("/api/admin/users"),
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
                    showReplyError(reply, tr("新增用户"));
                    return;
                }
                if (*refresh_list) (*refresh_list)();
            });
    });

    QObject::connect(edit_button, &QPushButton::clicked, &dialog,
                     [this, dialog_guard, table_guard, available_groups,
                      request_token,
                      selected_id, selected_username, refresh_list] {
        if (!dialog_guard || !table_guard) return;
        const int row = table_guard->currentRow();
        if (row < 0 || selected_id() == user_id_) return;
        const auto groups =
            table_guard->item(row, 2)->data(Qt::UserRole).toStringList();
        const bool admin = table_guard->item(row, 3)->text() == tr("是");
        const bool enabled = table_guard->item(row, 4)->text() == tr("启用");
        const auto form = EditAccountDialog(
            dialog_guard, tr("编辑用户"), selected_username(), groups,
            *available_groups, admin, enabled, false);
        if (!form || token_ != request_token) return;
        const auto url = apiUrl("/api/admin/users/" +
                                QString::number(selected_id()));
        sendRequest(
            MethodName("PUT"), url,
            QJsonDocument(form->body).toJson(QJsonDocument::Compact),
            "application/json",
            [this, dialog_guard, request_token,
             refresh_list](QNetworkReply* reply) {
                if (!dialog_guard) return;
                if (token_ != request_token) {
                    dialog_guard->reject();
                    return;
                }
                if (reply->error() != QNetworkReply::NoError) {
                    showReplyError(reply, tr("更新用户"));
                    return;
                }
                if (*refresh_list) (*refresh_list)();
            });
    });

    QObject::connect(password_button, &QPushButton::clicked, &dialog,
                     [this, dialog_guard, request_token, selected_id,
                      selected_username, refresh_list] {
        if (!dialog_guard) return;
        const auto id = selected_id();
        if (id <= 0 || id == user_id_) return;
        const auto password = PasswordDialog(dialog_guard);
        if (!password || token_ != request_token) return;
        const QJsonObject body{{"password", *password}};
        sendRequest(
            MethodName("POST"),
            apiUrl("/api/admin/users/" + QString::number(id) + "/password"),
            QJsonDocument(body).toJson(QJsonDocument::Compact),
            "application/json",
            [this, dialog_guard, request_token, selected_username,
             refresh_list](QNetworkReply* reply) {
                if (!dialog_guard) return;
                if (token_ != request_token) {
                    dialog_guard->reject();
                    return;
                }
                if (reply->error() != QNetworkReply::NoError) {
                    showReplyError(reply, tr("重置密码"));
                    return;
                }
                QMessageBox::information(
                    dialog_guard, tr("重置密码"),
                    tr("用户 %1 的密码已重置。")
                        .arg(selected_username()));
                if (*refresh_list) (*refresh_list)();
            });
    });

    QObject::connect(delete_button, &QPushButton::clicked, &dialog,
                     [this, dialog_guard, request_token, selected_id,
                      selected_username, refresh_list] {
        if (!dialog_guard) return;
        const auto id = selected_id();
        if (id <= 0 || id == user_id_) return;
        const auto username = selected_username();
        if (QMessageBox::question(
                dialog_guard, tr("删除用户"),
                tr("确定永久删除用户“%1”吗？该用户的个人权限规则也会从 "
                   "permissions.csv 中移除，操作无法直接撤销。")
                    .arg(username),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No) != QMessageBox::Yes ||
            token_ != request_token) {
            return;
        }
        sendRequest(
            MethodName("DELETE"),
            apiUrl("/api/admin/users/" + QString::number(id)), {}, {},
            [this, dialog_guard, request_token,
             refresh_list](QNetworkReply* reply) {
                if (!dialog_guard) return;
                if (token_ != request_token) {
                    dialog_guard->reject();
                    return;
                }
                if (reply->error() != QNetworkReply::NoError) {
                    showReplyError(reply, tr("删除用户"));
                    return;
                }
                if (*refresh_list) (*refresh_list)();
            });
    });
    QObject::connect(close_button, &QPushButton::clicked,
                     &dialog, &QDialog::accept);
    QObject::connect(&dialog, &QDialog::finished, &dialog,
                     [refresh_list] { *refresh_list = {}; });

    if (*refresh_list) (*refresh_list)();
    dialog.exec();
}
