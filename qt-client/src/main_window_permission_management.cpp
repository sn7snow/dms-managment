// SPDX-License-Identifier: GPL-3.0-or-later
#include "main_window_internal.h"

#include <QComboBox>
#include <QPointer>

#include <optional>

namespace {

std::optional<QJsonObject> EditPermissionDialog(
    QWidget* parent, const QString& title, const QJsonObject& current,
    const QStringList& principals) {
    QDialog dialog(parent);
    dialog.setWindowTitle(title);
    auto* layout = new QFormLayout(&dialog);
    auto* path_edit = new QLineEdit(
        current.value("path").toString(), &dialog);
    path_edit->setMaxLength(4096);
    path_edit->setPlaceholderText(
        QObject::tr("例如 /部门/目录/；目录规则以 / 结尾"));
    layout->addRow(QObject::tr("逻辑路径"), path_edit);

    auto* object_combo = new QComboBox(&dialog);
    object_combo->addItems(principals);
    const auto current_object = current.value("object").toString();
    if (!current_object.isEmpty() &&
        object_combo->findText(current_object) < 0) {
        object_combo->addItem(current_object);
    }
    if (!current_object.isEmpty()) {
        object_combo->setCurrentText(current_object);
    }
    layout->addRow(QObject::tr("对象"), object_combo);

    const std::array<std::pair<const char*, const char*>, 7> permission_labels{{
        {"read", "读"},
        {"write", "写"},
        {"delete", "删"},
        {"add_version", "手动增版"},
        {"delete_version", "手动删版"},
        {"upload", "上传"},
        {"rename", "重命名/移动"}}};
    std::array<QCheckBox*, permission_labels.size()> checks{};
    for (std::size_t index = 0; index < permission_labels.size(); ++index) {
        checks[index] = new QCheckBox(
            QObject::tr(permission_labels[index].second), &dialog);
        checks[index]->setChecked(
            current.value(QString::fromLatin1(permission_labels[index].first))
                .toBool(false));
        layout->addRow(checks[index]);
    }

    auto* save_mode = new QComboBox(&dialog);
    save_mode->addItem(QObject::tr("0 - 覆盖当前版本"), 0);
    save_mode->addItem(QObject::tr("1 - 新增下一个版本"), 1);
    const int save_index = save_mode->findData(
        current.value("save_mode").toInt(0));
    save_mode->setCurrentIndex(save_index < 0 ? 0 : save_index);
    layout->addRow(QObject::tr("保存策略"), save_mode);

    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted,
                     &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected,
                     &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return std::nullopt;

    const auto path = path_edit->text().trimmed();
    const auto object = object_combo->currentText().trimmed();
    if (path.isEmpty() || !path.startsWith('/') || object.isEmpty()) {
        QMessageBox::warning(parent, title,
                             QObject::tr("请输入以 / 开头的路径和权限对象。"));
        return std::nullopt;
    }
    QJsonObject rule{{"path", path},
                     {"object", object},
                     {"save_mode", save_mode->currentData().toInt()}};
    bool any_grant = false;
    for (std::size_t index = 0; index < permission_labels.size(); ++index) {
        const auto key =
            QString::fromLatin1(permission_labels[index].first);
        const bool allowed = checks[index]->isChecked();
        rule.insert(key, allowed);
        any_grant = any_grant || allowed;
    }
    if (object == "@all" && any_grant &&
        QMessageBox::warning(
            parent, QObject::tr("确认全体用户权限"),
            QObject::tr("此规则会向所有用户授予至少一项权限；权限按并集计算，"
                        "其他规则中的授权不会被此规则覆盖。请确认路径和权限位。"),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No) != QMessageBox::Yes) {
        return std::nullopt;
    }
    return rule;
}

void SetPermissionRow(QTableWidget* table, int row,
                      const QJsonObject& rule) {
    const auto set_cell = [table, row](int column, const QString& text) {
        table->setItem(row, column, new QTableWidgetItem(text));
    };
    auto* path = new QTableWidgetItem(rule.value("path").toString());
    path->setData(Qt::UserRole, rule);
    table->setItem(row, 0, path);
    set_cell(1, rule.value("object").toString());
    const std::array<const char*, 7> permission_names{
        "read", "write", "delete", "add_version", "delete_version",
        "upload", "rename"};
    for (std::size_t index = 0; index < permission_names.size(); ++index) {
        set_cell(static_cast<int>(index) + 2,
                 rule.value(QString::fromLatin1(permission_names[index]))
                         .toBool()
                     ? QObject::tr("是")
                     : QObject::tr("否"));
    }
    set_cell(9, rule.value("save_mode").toInt() == 1
                    ? QObject::tr("新增版本")
                    : QObject::tr("覆盖"));
}

}  // namespace

void MainWindow::showPermissionManagement() {
    if (token_.isEmpty() || !is_admin_) return;

    QDialog dialog(this);
    dialog.setWindowTitle(tr("权限管理"));
    dialog.resize(1160, 560);
    auto* layout = new QVBoxLayout(&dialog);
    auto* table = new QTableWidget(&dialog);
    table->setColumnCount(10);
    table->setHorizontalHeaderLabels(
        {tr("路径"), tr("对象"), tr("读"), tr("写"), tr("删"),
         tr("手动增版"), tr("手动删版"), tr("上传"),
         tr("重命名/移动"), tr("保存策略")});
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSortingEnabled(false);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setColumnWidth(0, 280);
    table->setColumnWidth(1, 150);
    layout->addWidget(table);

    auto* button_row = new QHBoxLayout;
    auto* refresh_button = new QPushButton(tr("刷新"), &dialog);
    auto* add_button = new QPushButton(tr("新增规则"), &dialog);
    auto* edit_button = new QPushButton(tr("编辑规则"), &dialog);
    auto* delete_button = new QPushButton(tr("删除规则"), &dialog);
    auto* save_button = new QPushButton(tr("保存更改"), &dialog);
    auto* close_button = new QPushButton(tr("关闭"), &dialog);
    save_button->setEnabled(false);
    edit_button->setEnabled(false);
    delete_button->setEnabled(false);
    button_row->addWidget(refresh_button);
    button_row->addWidget(add_button);
    button_row->addWidget(edit_button);
    button_row->addWidget(delete_button);
    button_row->addWidget(save_button);
    button_row->addStretch();
    button_row->addWidget(close_button);
    layout->addLayout(button_row);

    QPointer<QDialog> dialog_guard(&dialog);
    QPointer<QTableWidget> table_guard(table);
    const QString request_token = token_;
    auto revision = std::make_shared<QString>();
    auto principals = std::make_shared<QStringList>();
    auto dirty = std::make_shared<bool>(false);
    const auto update_selection_actions =
        [table_guard, edit_button, delete_button] {
            const bool selected =
                table_guard && table_guard->currentRow() >= 0;
            if (edit_button != nullptr) edit_button->setEnabled(selected);
            if (delete_button != nullptr) delete_button->setEnabled(selected);
        };
    QObject::connect(table, &QTableWidget::itemSelectionChanged,
                     &dialog, update_selection_actions);

    auto refresh_list = std::make_shared<std::function<void()>>();
    *refresh_list = [this, dialog_guard, table_guard, request_token,
                     revision, principals, dirty, save_button,
                     update_selection_actions] {
        if (!dialog_guard || !table_guard) return;
        if (token_ != request_token) {
            dialog_guard->reject();
            return;
        }
        sendRequest(
            MethodName("GET"), apiUrl("/api/admin/permissions"), {}, {},
            [this, dialog_guard, table_guard, request_token, revision,
             principals, dirty, save_button,
             update_selection_actions](QNetworkReply* reply) {
                if (!dialog_guard || !table_guard) return;
                if (token_ != request_token) {
                    dialog_guard->reject();
                    return;
                }
                if (reply->error() != QNetworkReply::NoError) {
                    showReplyError(reply, tr("读取权限规则"));
                    return;
                }
                const auto document =
                    QJsonDocument::fromJson(reply->readAll());
                if (!document.isObject() ||
                    !document.object().value("revision").isString() ||
                    !document.object().value("rules").isArray() ||
                    !document.object().value("principals").isArray()) {
                    QMessageBox::warning(
                        dialog_guard, tr("权限管理"),
                        tr("服务器返回的权限数据格式无效。"));
                    return;
                }
                const auto object = document.object();
                *revision = object.value("revision").toString();
                principals->clear();
                for (const auto& principal :
                     object.value("principals").toArray()) {
                    if (!principal.isObject() ||
                        !principal.toObject().value("name").isString()) {
                        QMessageBox::warning(
                            dialog_guard, tr("权限管理"),
                            tr("服务器返回了无效的权限对象。"));
                        return;
                    }
                    principals->push_back(
                        principal.toObject().value("name").toString());
                }
                table_guard->setRowCount(0);
                for (const auto& value : object.value("rules").toArray()) {
                    if (!value.isObject()) {
                        QMessageBox::warning(
                            dialog_guard, tr("权限管理"),
                            tr("服务器返回了无效的权限规则。"));
                        return;
                    }
                    const int row = table_guard->rowCount();
                    table_guard->insertRow(row);
                    SetPermissionRow(table_guard, row, value.toObject());
                }
                *dirty = false;
                save_button->setEnabled(false);
                table_guard->resizeRowsToContents();
                update_selection_actions();
            });
    };
    const auto mark_dirty = [dirty, save_button] {
        *dirty = true;
        if (save_button != nullptr) save_button->setEnabled(true);
    };
    const auto refresh_with_confirmation =
        [this, dialog_guard, dirty, refresh_list, request_token] {
            if (*dirty &&
                QMessageBox::question(
                    dialog_guard, tr("放弃未保存更改"),
                    tr("刷新会丢弃当前未保存的规则更改，是否继续？"),
                    QMessageBox::Yes | QMessageBox::No,
                    QMessageBox::No) != QMessageBox::Yes) {
                return;
            }
            if (token_ != request_token) {
                dialog_guard->reject();
                return;
            }
            if (*refresh_list) (*refresh_list)();
        };

    QObject::connect(refresh_button, &QPushButton::clicked,
                     &dialog, refresh_with_confirmation);
    QObject::connect(add_button, &QPushButton::clicked, &dialog,
                     [dialog_guard, table_guard, principals, mark_dirty] {
        const auto rule = EditPermissionDialog(
            dialog_guard, QObject::tr("新增权限规则"), {}, *principals);
        if (!rule || !table_guard) return;
        const int row = table_guard->rowCount();
        table_guard->insertRow(row);
        SetPermissionRow(table_guard, row, *rule);
        table_guard->setCurrentCell(row, 0);
        mark_dirty();
    });
    QObject::connect(edit_button, &QPushButton::clicked, &dialog,
                     [dialog_guard, table_guard, principals, mark_dirty] {
        if (!table_guard) return;
        const int row = table_guard->currentRow();
        if (row < 0 || table_guard->item(row, 0) == nullptr) return;
        const auto current =
            table_guard->item(row, 0)->data(Qt::UserRole).toJsonObject();
        const auto rule = EditPermissionDialog(
            dialog_guard, QObject::tr("编辑权限规则"), current, *principals);
        if (!rule) return;
        SetPermissionRow(table_guard, row, *rule);
        mark_dirty();
    });
    QObject::connect(delete_button, &QPushButton::clicked, &dialog,
                     [dialog_guard, table_guard, mark_dirty] {
        if (!table_guard) return;
        const int row = table_guard->currentRow();
        if (row < 0) return;
        if (QMessageBox::question(
                dialog_guard, QObject::tr("删除权限规则"),
                QObject::tr("确定从权限表中删除所选规则吗？"),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        table_guard->removeRow(row);
        mark_dirty();
    });
    QObject::connect(save_button, &QPushButton::clicked, &dialog,
                     [this, dialog_guard, table_guard, request_token,
                      revision, dirty, save_button, refresh_list] {
        if (!dialog_guard || !table_guard || !*dirty ||
            revision->isEmpty()) {
            return;
        }
        QJsonArray rules;
        for (int row = 0; row < table_guard->rowCount(); ++row) {
            if (table_guard->item(row, 0) == nullptr) {
                QMessageBox::warning(
                    dialog_guard, tr("保存权限规则"),
                    tr("规则列表中存在无效行，请刷新后重试。"));
                return;
            }
            rules.append(
                table_guard->item(row, 0)->data(Qt::UserRole).toJsonObject());
        }
        if (token_ != request_token) {
            dialog_guard->reject();
            return;
        }
        const QJsonObject body{{"revision", *revision}, {"rules", rules}};
        save_button->setEnabled(false);
        sendRequest(
            MethodName("PUT"), apiUrl("/api/admin/permissions"),
            QJsonDocument(body).toJson(QJsonDocument::Compact),
            "application/json",
            [this, dialog_guard, request_token, dirty, save_button,
             refresh_list](QNetworkReply* reply) {
                if (!dialog_guard) return;
                if (token_ != request_token) {
                    dialog_guard->reject();
                    return;
                }
                if (reply->error() != QNetworkReply::NoError) {
                    save_button->setEnabled(true);
                    showReplyError(reply, tr("保存权限规则"));
                    return;
                }
                *dirty = false;
                if (*refresh_list) (*refresh_list)();
            });
    });
    QObject::connect(close_button, &QPushButton::clicked, &dialog,
                     &QDialog::accept);

    if (*refresh_list) (*refresh_list)();
    dialog.exec();
}
