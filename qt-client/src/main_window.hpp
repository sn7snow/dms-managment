// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QHash>
#include <QByteArray>
#include <QList>
#include <QMainWindow>
#include <QPair>
#include <QQueue>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>

#include <functional>
#include <memory>

class QCloseEvent;
class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QNetworkRequest;
class QJsonObject;
class QPlainTextEdit;
class QPushButton;
class QSlider;
class QPoint;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    struct OpenDocument {
        QString local_file;
        bool editable = false;
        bool lock_held = false;
        QString occupied_by;
        QString locked_at;
        int base_version = 0;
    };

    struct FolderUploadJob {
        QString source_directory;
        QString target_directory;
        QStringList directories;
        QStringList files;
        qsizetype next_directory = 0;
        qsizetype next_file = 0;
    };

    using ReplyHandler = std::function<void(QNetworkReply*)>;
    using TransferHandler = std::function<void(bool)>;

    void connectToServer();
    void logout();
    void showUserManagement();
    void showGroupManagement();
    void showPermissionManagement();
    void refreshTree();
    void loadChildren(QTreeWidgetItem* parent);
    void addNode(QTreeWidgetItem* parent, const QJsonObject& node);
    void openFile(QTreeWidgetItem* item, const QString& application = {});
    void downloadCurrent(QTreeWidgetItem* item);
    void downloadArchive(QTreeWidgetItem* item);
    void uploadLocalFile(QTreeWidgetItem* item);
    bool isAllowedUploadExtension(const QString& path) const;
    void uploadFolder(QTreeWidgetItem* item, const QString& source_directory);
    void uploadNextFolderDirectory(
        const std::shared_ptr<FolderUploadJob>& job);
    void uploadNextFolderFile(const std::shared_ptr<FolderUploadJob>& job);
    void uploadCurrent(QTreeWidgetItem* item);
    void requestEdit(QTreeWidgetItem* item);
    void closeDocument(const QString& path);
    void releaseServerLock(const QString& path);
    void releaseAllServerLocks();
    void sendHeartbeats();
    void pollNotifications();
    void showNextNotification();
    void showContextMenu(const QPoint& position);
    void createDirectory(QTreeWidgetItem* item);
    void renameNode(QTreeWidgetItem* item);
    void deleteNode(QTreeWidgetItem* item);
    void addManualVersion(QTreeWidgetItem* item);
    void showVersions(QTreeWidgetItem* item);
    void downloadVersion(const QString& path, int revision);
    void deleteVersion(const QString& path, int revision);

    QUrl apiUrl(const QString& route,
                const QList<QPair<QString, QString>>& query = {}) const;
    QNetworkRequest makeRequest(const QUrl& url) const;
    void sendRequest(const QByteArray& method, const QUrl& url,
                     const QByteArray& body, const QByteArray& content_type,
                     ReplyHandler handler,
                     const QList<QPair<QByteArray, QByteArray>>& headers = {});
    void sendFileRequest(
        const QByteArray& method, const QUrl& url, const QString& source,
        const QByteArray& content_type, const QString& operation,
        ReplyHandler handler,
        const QList<QPair<QByteArray, QByteArray>>& headers = {});
    void downloadToFile(const QUrl& url, const QString& destination,
                       const QString& operation, TransferHandler handler);
    void showReplyError(QNetworkReply* reply, const QString& operation);
    QTreeWidgetItem* selectedItem() const;
    void setItemLockState(const QString& path, const QString& occupied_by,
                          const QString& locked_at = {});
    void reloadParent(const QString& path);

    QNetworkAccessManager* network_;
    QPushButton* connect_button_;
    QPushButton* refresh_button_;
    QPushButton* user_management_button_;
    QPushButton* group_management_button_;
    QPushButton* permissions_button_;
    QPushButton* open_button_;
    QPushButton* save_button_;
    QPushButton* release_all_button_;
    QSlider* overlay_slider_;
    QLabel* status_label_;
    QPlainTextEdit* message_view_;
    QTreeWidget* tree_;
    QTimer* heartbeat_timer_;
    QTimer* notifications_timer_;
    QTimer* message_timer_;
    QTemporaryDir temporary_dir_;
    QUrl base_url_;
    QString token_;
    QString username_;
    qint64 user_id_ = 0;
    bool is_admin_ = false;
    QStringList allowed_upload_extensions_;
    bool upload_policy_loaded_ = false;
    QQueue<QString> notification_queue_;
    QStringList displayed_notifications_;
    bool notifications_request_in_flight_ = false;
    bool heartbeat_request_in_flight_ = false;
    quint64 next_children_request_id_ = 0;
    QHash<QString, quint64> children_requests_;
    QStringList pending_expanded_paths_;
    QHash<QString, OpenDocument> open_documents_;
    QHash<QString, QTreeWidgetItem*> nodes_;
    QUrl configured_server_url_;
};
