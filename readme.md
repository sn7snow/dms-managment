# Drawing File Management System 产品说明

当前版本：**v2.3.1**。版本历史和版本功能概览见 [version.md](./version.md)。

## 1. 产品概述

Drawing File Management System（DMS）用于在局域网内集中管理图纸和其他文件。Linux 服务端保存文件、版本、权限和审计信息；Windows Qt 客户端提供浏览、上传、下载、编辑锁和版本管理界面。

本说明覆盖功能、用户操作、权限逻辑、主要技术实现、配置和维护。当前部署目录为 `/opt/dms`，Qt 客户端可以在 Windows 或 Linux 桌面运行。

## 2. 功能一览

- **账号登录**：服务端验证账号和 PBKDF2-HMAC-SHA256 密码摘要；失败登录按「账号 + 来源 IP」限速退避（单次锁定最长 60 秒，不会因攻击者刷失败而把账号长期锁死），同一时刻最多 2 个登录在计算摘要，超出返回 `SERVER_BUSY`；会话令牌 8 小时过期；客户端不保存密码或会话令牌。
- **目录浏览**：按权限过滤目录和文件，目录采用展开时加载。
- **属性列表**：显示名称、修改日期、类型、大小、创建者、权限、版本、锁定用户和锁定时间；列宽可拖动调整，列也可拖动换序。日期格式为 `年-月-日 时:分:秒`，文件大小自动选择单位，权限列以八位 0/1 字符串显示；前七位依次表示读、写、删、手动增版、手动删版、上传、重命名/移动，第八位为保存策略。保存策略含义由消息面板说明，版本列使用 `vN`。没有系统消息时，消息面板会显示权限说明、双击打开/锁定与刷新提示、问题反馈邮箱。
- **上传本地文件或文件夹**：可选择本机文件或文件夹上传到当前目录；如果选中的是文件，则目标为该文件所在目录。文件夹结构会递归创建。服务端以流式方式接收，单文件上限为 4 GiB；可上传扩展名由服务端配置文件决定。
- **图纸编辑**：打开文件时先向服务端申请编辑锁，再下载到本地临时目录并调用系统关联程序。只有具备"写"权限的用户才能取得编辑锁；没有获得锁（包括只有读权限的用户）时按只读方式打开。
- **保存编辑内容**：CAD 程序保存到本地临时文件后，在客户端选择“保存当前编辑内容”，将本地修改上传回同一服务器路径。
- **下载文件**：将服务器文件或指定历史版本保存到用户选择的本地路径。
- **目录归档下载**：右击可读目录可下载 tar 归档；只包含当前用户有读取权限的普通文件和目录，不跟随符号链接。
- **版本管理**：文件上传/保存产生版本快照；自动保留最新 20 个版本及近 30 天每天最早的一个版本；可查看版本、下载旧版本、手动新增版本，以及按权限删除非最新版本。
- **目录与文件管理**：按授权新建目录、重命名/移动文件或目录、删除文件；目录删除走审批流程。
- **占用锁提示**：名称列显示红色锁图标，悬停可查看占用者。
- **版本冲突保护**：保存编辑副本时携带打开文件时的版本号；服务器检测到版本已变化会拒绝覆盖，并要求用户重新下载。
- **请求编辑和临时消息**：右击文件可请求当前编辑者释放文件；文件释放和编辑请求会实时通知已登录客户端。消息不写入磁盘，只在界面固定三行区域中显示，每两秒显示一条，最多保留最近三条。

## 2.1 许可证说明

DMS 服务端和客户端源码采用 GPL-3.0-or-later，仓库中的 `LICENSE` 为 GPLv3 正文。Qt 库按具体 Qt 模块和发行版本自身的许可条款使用；Qt 常见模块提供 LGPLv3/GPLv3 等许可选项，但并非所有模块的选项都相同。本客户端使用 Qt Widgets 和 Qt Network，并通过动态链接 Qt。

动态链接本身不会免除 GPL 或 LGPL 义务。分发 DMS 时仍需提供 DMS 对应源码及 GPLv3 许可文本；若以 LGPLv3 条款使用 Qt 库，还需按 LGPLv3 履行 Qt 库源码/修改、许可通知和用户替换或重新链接所需材料等义务。分发前应根据实际使用的 Qt 模块、构建方式和 Qt 发行包许可证逐项核对；本说明不是法律意见。

## 3. 用户操作逻辑

### 3.1 连接和登录

1. 启动 `dms-qt-client`。
2. 点击“连接并登录”，在弹窗中输入服务器 IP、用户名和密码。连接使用的协议与端口从程序目录的 `server-connection.json` 读取，不会在主窗口或登录弹窗中显示。
3. 确认 CA 已安装到客户端操作系统信任存储，且输入的 IP 与服务器证书 SAN 匹配。
4. 登录后主窗口不显示服务器地址。若需改用其他服务器 IP，可在下次连接时输入；协议和端口仍由 `server-connection.json` 决定。失败登录按「用户名 + 来源 IP」累计；连续失败 5 次后从 15 秒起退避，单次最长 60 秒，且只影响同一来源地址。会话令牌 8 小时过期，过期后重新登录。

### 3.2 上传本地文件

1. 选中目标目录，或选中目标文件（此时目标目录为该文件的父目录）。
2. 点击“上传本地文件”或右键选择“上传本地文件到此目录…”。
3. 在本机文件选择框中选择文件。
4. 服务端根据 `permissions.csv` 的“上传”权限检查目标路径。成功后文件写入服务器、生成版本快照并刷新列表。

文件重名时，服务端以新上传内容替换当前文件内容，同时创建新版本。文件被其他用户持有未过期编辑锁时，上传会被拒绝，避免覆盖正在编辑的内容。

选择文件夹时，客户端先递归创建远端目录，再逐个上传文件；每个目录和文件仍由服务端分别执行上传权限检查。遇到无法读取的本地文件或服务端拒绝时，上传会中断并显示错误。

单文件上限为 4 GiB。导入和编辑保存的扩展名按服务端白名单和黑名单判断，不区分大小写；黑名单优先，另外一组代码内保护的可执行文件/脚本扩展名不可通过配置白名单放行。Qt 客户端登录后从服务端读取当前策略用于提前提示，最终校验始终由服务端执行。

文件传输使用流式 I/O 和进度条，不会将整个大文件一次性装入客户端或服务端内存。服务端在 `/opt/dms/.http-tmp` 中以仅服务账号可访问的临时目录接收请求体；处理结束后会清理临时文件。非文件请求体限制为 1 MiB，上传和编辑保存请求体限制为 4 GiB。

服务端对 HTTP 请求头、请求体和响应写入分别设置 10 秒、300 秒和 60 秒超时。版本自动清理在对应文件锁保护下进行；超过保留策略的历史版本会被删除。

右击可读目录选择“下载文件夹为 tar…”可下载归档。归档采用 tar 格式，不增加压缩库依赖；归档只包含用户可读的普通文件/目录，不包含符号链接和无读取权限的项目。

### 3.3 编辑和锁

1. 双击可读文件，客户端调用 `/api/file/open` 申请锁。
2. 服务端允许申请时，客户端下载文件到本机临时目录并打开；其他用户若已持有该文件锁，则以只读方式打开。
3. 编辑者在 CAD 应用中保存文件后，回到客户端点击“保存当前编辑内容”。这与“上传本地文件”是不同操作：前者保存已经打开的图纸，后者从任意本地路径导入文件。编辑保存由服务端按权限表“保存策略”处理：`0` 覆盖当前最新版本，`1` 新增下一个版本；该策略在服务端执行，不需要重新部署 Windows 客户端。
4. 关闭文件时通过 `/api/file/close` 释放锁；客户端也会定期发送 heartbeat。

锁采用 30 分钟滑动租约：服务端连续 30 分钟未收到该客户端的 heartbeat 才会清除锁，后台每约 5 秒检查一次。Qt 客户端对仍登记在“已打开文件”列表中的可编辑文件每 5 分钟续约一次。因此，外部 CAD 程序关闭文件本身不会停止续约；请在客户端右击该文件并选择“关闭文件并释放占用锁”。客户端崩溃、退出或网络中断导致心跳停止时，锁会在最后一次心跳后约 30 分钟过期。锁定时间按 Asia/Shanghai（UTC+08:00）显示。

右击文件选择“请求编辑”后，其他已登录客户端会看到“用户xxx想要编辑'文件路径'，请求释放。”；文件锁正常释放或过期时会显示“文件路径已经释放。”。消息只保存在服务端内存中的在线会话队列，退出登录后不保留。

通知队列每个会话最多保留最近 100 条，超出时丢弃最旧消息。服务端定期清理过期会话和登录失败状态；审计队列最多缓存 10,000 条，登录、保存、上传、删除等安全关键事件在队列满载时会短暂等待而不是直接丢弃，其余事件丢弃数量会写入审计日志。审计文件由属主以 0600 权限追加写入，文件下载、历史版本下载与目录归档也会写入审计。

### 3.4 删除和审批

- 文件删除按权限直接执行。
- 目录删除提交审批请求；目录会先对用户隐藏，之后由审批任务处理。
- 审批任务每日运行一次，也可以按部署者维护的计划任务执行。
- 审批队列位于 `/opt/dms/admin/pending_delete.csv`，在文件库之外，Qt 客户端不能浏览或编辑。四列依次为提交用户、逻辑路径、状态、请求时间；`0` 表示待处理、`1` 表示批准、`2` 表示拒绝。只应修改真实待处理记录的状态，不应伪造记录或改写路径；批准目录会被递归删除。cron 会拒绝删除文件库根目录。
- 队列属于高权限控制数据，仅授权给受信任的系统操作者。不要通过 Samba 或文件 API 共享写入；编辑时应确保 cron 任务没有运行，完成后再恢复定时器。需立即处理时可运行 `sudo systemctl start dms-cron.service`。

文件/版本目录重命名会先持久化到 `/opt/dms/admin/rename_intent.jsonl`，完成后追加完成记录。服务启动时会检查未完成事务，并根据磁盘状态恢复文件与版本目录；跨文件系统移动会明确失败，不会留下无记录的半完成状态。

## 4. 用户、组和权限

### 4.1 用户、组和账户安全

v2.3.0 起，应用账户与组成员关系由 `/opt/dms/etc/users.sqlite` 管理，数据库只保存密码盐值与 PBKDF2-HMAC-SHA256 哈希，不保存明文密码。应用账户不是 Linux 系统账户；不会创建 shell 登录用户，也不会读写 `/etc/passwd` 或 `/etc/group`。

SQLite 使用以下关系：

| 表 | 内容 |
|---|---|
| `users` | 稳定用户 ID、用户名、密码哈希、管理员标志、启用状态 |
| `dms_groups` | 组 ID 和组名 |
| `user_groups` | 用户与组的多对多成员关系 |

用户可以属于多个组，文件访问权限仍由 `permissions.csv` 决定。`admin` 允许访问客户端的用户、组和权限管理功能，但不会绕过文件 ACL，也不会授权编辑删除审批队列。

#### 首次升级与数据库文件

首次启动 v2.3.0 时，服务会将旧版 `config.json` 中的用户、密码哈希、所属组和管理员标志导入 SQLite；同时核对权限 CSV 中的 ACL 主体，为可识别的组名建立组记录。首次迁移成功后，`config.json` 的 `users` 字段只作为旧配置留存，不再是在线账户的权威来源；之后新增、删除或修改用户都通过客户端完成。迁移状态记录在 `/opt/dms/etc/users.sqlite.migrated` 中，防止数据库丢失后自动从旧配置复活已删除账户。

`users.sqlite`、迁移标记、用户/组 ACL 变更事务文件及其备份都应由服务账号拥有且不可被其他用户读写。部署脚本会收紧 `/opt/dms/etc` 目录和已存在数据库/标记的权限；服务创建的新数据库文件使用仅属主可读写的权限。**备份时将 SQLite 数据库、迁移标记和 `permissions.csv` 作为一组保存**，并限制备份访问。运行服务时不要直接编辑 SQLite 文件。

如果数据库缺失但迁移标记仍在，服务会拒绝启动，而不会把旧 `config.json` 账户重新导入。请停止服务后恢复一致的数据库、标记和权限 CSV 备份；如果数据库损坏或迁移被中断，不要直接删除标记来绕过检查，应先保全数据并核对备份。

#### 客户端用户管理

管理员登录后，点击主窗口“刷新”后面的“用户管理”按钮，可新增、删除、改名、改组、重置密码以及停用/启用用户。每次账户变更都会撤销目标用户的现有会话并释放其文件锁；目标用户需要重新登录。用户管理 API 在服务端重新检查管理员身份，按钮的隐藏/禁用不是授权边界。

- 新账户和重置密码要求至少 9 字节、最多 256 字节；密码经 API 请求发送到服务端计算 PBKDF2 哈希，不进入审计日志。远程连接必须使用 TLS。
- 管理员不能在这个管理窗口修改或删除自己的账户；必须由另一位管理员操作。
- 系统始终拒绝删除、停用或降级最后一位启用管理员。部署时应至少保留一位可用管理员。
- 用户名不能重复，也不能再次使用已经删除或改名释放的旧用户名，避免遗留 ACL 被重新激活。
- 用户管理窗口可调整用户的组成员关系；组本身通过主窗口的“组管理”按钮新增、改名或删除。组 ID 稳定，改名会保留所有成员，并同步修改权限表中精确匹配的组 ACL 主体。若组名同时也是用户名且存在同名 ACL，服务会拒绝改名，因为 CSV 无法区分该规则原本属于用户还是组。
- 删除组只允许在该组没有成员、且 `permissions.csv` 没有该组规则时进行。不会静默移除成员或授权规则；需要先在用户管理/权限窗口中处理引用。新建组本身不会授予文件访问权限。

改名时，如果 `permissions.csv` 有精确匹配的用户主体行，服务会保留权限位并同步改名；删除用户时会删除其精确匹配的个人 ACL 行，防止同名新账户继承旧授权。组改名也会保留原组 ACL 的权限位并同步改名。涉及权限文件变更时，服务会先在 `/opt/dms/etc` 留下受限权限的权限文件备份，并使用事务记录支持中断恢复。如果用户名同时作为一个组名并出现在 ACL 中，或新用户名已有 ACL 规则，服务会拒绝该改名/删除请求，避免误改组授权或意外合并权限；请先由系统操作者审查 ACL 主体冲突。

组名来自现有成员关系和权限 CSV 中可识别的组主体；服务在权限文件重新加载时同步加入新出现的组名，但不会自动删除组。权限 CSV 的主体字段没有独立的“用户/组”类型标记，因此迁移时无法消除同名歧义。不要让用户名和组名重名；变更前核对相关 ACL。

### 4.2 `permissions.csv`

服务器运行权限表为 `/opt/dms/etc/permissions.csv`。当前 10 列如下：

| 列 | 含义 |
|---|---|
| 路径 | 逻辑文件/目录路径；以 `/` 结尾表示目录继承规则 |
| 对象(部门/用户) | 用户名、组名或 `@all` |
| 读 | 列出/读取对象 |
| 写 | 编辑已存在文件或创建目录等写操作 |
| 删 | 删除文件或提交目录删除 |
| 手动增版 | 手动创建版本 |
| 手动删版 | 删除非最新版本 |
| 保存策略 | `0` 覆盖当前最新版本（版本号不变）；`1` 新增下一个版本。此策略控制“保存当前编辑内容”，不改变上传始终新增版本的行为 |
| 上传 | 从用户本机导入新文件；目标同名文件已存在时还必须持有"写"权限，即上传不隐含编辑权限 |
| 重命名/移动 | 允许将文件或目录移动到目标路径；源、目标均需授权 |

权限值为 `1` 授权，`0` 不授权。旧的 8/9 列规则仍可读取；缺少的上传或重命名位默认拒绝。路径规则沿父目录继承；同一对象以最具体匹配路径为准；同一优先级以及用户所属多个组的授权按并集计算。由于规则采用授权并集，`@all` 的授权会与用户/组授权相加；不要把 `@all` 的写/上传/重命名授权用于需要组隔离的目录。

管理员登录后可点击主窗口“权限”按钮查看和编辑规则；可新增、编辑、删除多条规则后统一保存。权限管理 API 会在服务端校验每个字段、路径和主体；客户端不直接读写服务器文件。当前规则数据仍以 `/opt/dms/etc/permissions.csv` 为唯一权威来源，**不会迁入 SQLite**。SQLite 只保存账户、组及成员关系。

保存操作使用读取时返回的 SHA-256 文件版本号；若另一个管理员或系统操作者已经修改 CSV，旧版本提交会被拒绝，需刷新后重新编辑。保存前服务端严格解析完整文件；存在无效行时拒绝保存，避免静默丢弃坏行。有效变更会先保留一份权限受限的 `/opt/dms/etc/permissions-admin-backup.csv`，再原子替换 CSV 并重新加载；备份为最近一次更新前的版本。旧的 8/9 列行在界面中按缺失位拒绝处理，保存时会规范化成 10 列，权限含义不变。

权限按并集计算，没有“拒绝规则覆盖其他允许规则”的语义。为 `@all` 或组新增允许位可能扩大多个用户的权限；界面会对 `@all` 授权显示额外确认。请在保存前核对路径继承、对象及所有权限位。权限管理不会给管理员额外的文件访问权。

保存策略只在用户有写权限并保存已打开文件时生效。多组或用户规则的写授权按并集合并；若任一匹配的写授权配置为 `1`，保存时新增版本，否则覆盖当前最新版本。首次保存仍会建立 `rev_1`。

建议对组目录明确加入 `@all` 的全拒绝行，再为该目录的组和成员添加允许行。例如：

```csv
/g1/,@all,0,0,0,0,0,0,0,0
/g1/,g1,1,1,1,1,1,1,1,0
/g1/,u01,1,1,1,1,1,1,1,0
/g1/,u02,1,1,1,1,1,1,1,0
```

服务器会监测权限文件修改并重新加载。修改前建议备份，且确保 CSV 的字段数和每项权限值有效。

### 4.3 管理员权限说明

SQLite 中 `users.is_admin=1` 的启用账户可以使用用户、组和权限管理 API；其他账户即使直接构造请求也会由服务端拒绝。管理员角色不提供文件操作特权，文件浏览、下载、上传、编辑和删除仍按 `permissions.csv` 检查。目录删除审批队列仍由受信任的系统操作者维护，不开放给 Qt 管理窗口。

## 5. 连接配置与 IP/端口变更

### 5.1 Qt 客户端连接文件

连接参数保存在英文命名的 JSON 文件 `server-connection.json`：

- 项目模板：[`server/etc/server-connection.json`](./server/etc/server-connection.json)
- Linux 部署目录：`/opt/dms/etc/server-connection.json`
- Windows Qt 客户端：将该文件复制到 `dms-qt-client.exe` 同一目录。CMake 构建时也会把模板复制到构建输出目录。

配置示例：

```json
{
  "server": {
    "scheme": "https",
    "host": "192.168.1.120",
    "port": 8080
  }
}
```

服务器 IP 变化后，可将 `host` 改为新地址，或在连接弹窗中输入新 IP；端口变化时改 `port`。协议、端口不会在界面显示，连接时始终使用此文件中的设置。配置文件缺失或无效时，客户端会提示错误并禁用连接。也可用以下方式指定其他配置文件：

```powershell
.\dms-qt-client.exe --connection-config "C:\DMS\server-connection.json"
```

### 5.2 服务端监听和网络安全

服务端监听参数在 `/opt/dms/etc/config.json` 的 `listen_address` 和 `port`：

- `listen_address: "0.0.0.0"` 表示监听所有网络接口，不是客户端要连接的 IP。
- `port` 是服务端端口，应与客户端连接 JSON 中的端口保持一致。
- TLS 证书和密钥路径由 `tls_cert_file` 与 `tls_key_file` 配置。
- `tls_ca_file` 是供 `dms-cron` 验证本机 HTTPS 服务端证书的 CA 公钥证书路径。不要把 CA 私钥填入该字段。

局域网部署时，除更新客户端连接 JSON 外，还要确认服务器端口可达、Windows/WSL 或 Linux 防火墙允许该端口、证书 SAN 覆盖客户端使用的主机名/IP，并且客户端信任签发 CA。不要为解决证书问题关闭 TLS 校验。

`server-connection.json` 只保存地址，不保存密码或 token；可以分发给客户端。`config.json` 包含密码摘要与内部 refresh token，应保持受限权限，不要分发或提交到版本库。

refresh token:只是内部server-cron用来在本地回环是通知服务器：server-cron已完成审批删除，你（服务器）需要重新加载。该token可以自己定义，但必需大于等于32字符，不能是点位符，不能是单一字符。推荐 openssl rand -base64 48 生成一个。

#### 开发环境证书生成

项目根目录的 `generate_tls.sh` 用于本地开发环境。运行 `./generate_tls.sh` 会在本目录生成 `tls/`，其中包含 `ca.key`、`ca.crt`、`server.key` 和 `server.crt`；同时将服务运行需要的 `server.crt`、`server.key`、`ca.crt` 安装到 `/opt/dms/etc/tls/`。CA 私钥 `ca.key` 不会复制到服务器目录。脚本要求 `openssl`，安装到 `/opt/dms` 时需要 sudo；也可用 `./generate_tls.sh --generate-only` 仅生成本地文件。

证书 SAN 包含 `127.0.0.1`、`localhost`，以及 `192.168.1.1` 至 `192.168.1.254` 的每个 IPv4 地址。X.509 证书不支持在 IP SAN 中写 CIDR 通配范围，因此脚本逐个列出 `192.168.1.0/24` 的可用主机地址；`.0` 是网段地址、`.255` 是广播地址，都不是服务器监听地址。更换子网时需要重新签发证书。

证书复制后，在 `/opt/dms/etc/config.json` 中设置以下路径，并将 `listen_address` 设为服务器实际绑定的地址（例如 `192.168.1.120`，不要填网段地址）：

```json
{
  "tls_cert_file": "/opt/dms/etc/tls/server.crt",
  "tls_key_file": "/opt/dms/etc/tls/server.key",
  "tls_ca_file": "/opt/dms/etc/tls/ca.crt"
}
```

脚本不会改写 `config.json`、客户端连接配置或重启服务。客户端应使用 `https`，主机名/IP 必须与证书 SAN 匹配。自签名开发 CA 还需安装到 Qt 客户端所在操作系统的信任存储；服务器上的 `tls_ca_file` 仅供服务端 cron 使用，不会自动使 Qt 客户端信任 CA。所有生成文件和脚本都被 `.gitignore` 忽略；不要把 `ca.key` 或 `server.key` 复制到客户端。

### 5.3 上传扩展名策略

服务端启动时从以下配置文件加载上传类型策略：

- `/opt/dms/etc/upload-allowlist.txt`：允许的扩展名，每行一个，例如 `dwg`；可写成 `.dwg`，大小写不敏感。
- `/opt/dms/etc/upload-denylist.txt`：额外拒绝的扩展名，格式相同。扩展名只要在黑名单中就会拒绝，即使它同时出现在白名单。

两份文件都必须存在且为普通文件。白名单不能为空；黑名单可以只有注释/空行。空行和以 `#` 开始的注释行会被忽略。策略文件缺失、不可读或格式错误时，服务端会拒绝启动，而不是退回到默认放行。客户端通过登录后的 `/api/upload-policy` 获取有效白名单，文件夹上传会先检查全部文件；即使客户端被绕过，服务端仍会在接收文件前和处理时再次校验。

服务端还包含不可由配置覆盖的危险扩展名保护规则：`app,apk,asp,aspx,bash,bat,cgi,cmd,com,deb,desktop,dylib,dll,exe,fish,hta,jar,js,lnk,msi,php,pl,ps1,psm1,py,pyw,rb,reg,rpm,scr,sh,so,vbs,wsf,zsh`。修改白/黑名单不会解除这些保护。修改名单后，重启服务生效：

```sh
sudoedit /opt/dms/etc/upload-allowlist.txt
sudoedit /opt/dms/etc/upload-denylist.txt
sudo systemctl restart dms-server.service
sudo systemctl status dms-server.service
```

配置文件应仅允许系统操作者修改，并确保服务账号有读取权限。项目模板位于 [`server/etc/upload-allowlist.txt`](./server/etc/upload-allowlist.txt) 和 [`server/etc/upload-denylist.txt`](./server/etc/upload-denylist.txt)；首次部署时将它们复制到 `/opt/dms/etc/`，不要在升级时覆盖已有的现场策略。

### 5.4 Cron、内部刷新和 CA 信任

`dms-server` 与 `dms-cron` 是两个独立进程。每日 cron 任务处理 `/opt/dms/admin/pending_delete.csv` 中已批准或拒绝的目录删除记录后，需要通知正在运行的服务端重新加载审批状态和文件索引。cron 因而会连接到 `https://127.0.0.1:<port>/api/internal/refresh`，并在请求头中附带 `config.json` 的 `refresh_token`。该接口只接受回环来源（127.0.0.1/::1）的请求，token 以常量时间比较，匹配时才刷新；服务启动时会拒绝仍为模板占位值的 `refresh_token`，并要求配置文件不可被同组或其他用户写入。

即使目标是本机回环地址，这仍是网络连接，而不是进程内函数调用。cron 会验证服务端证书的信任链，并确认 leaf 证书覆盖 `127.0.0.1`。这样可以避免在端口被其他程序占用、服务配置异常或本机通信被干扰时，把内部 refresh token 交给冒充 DMS 服务端的程序；TLS 同时保护请求内容在传输中的机密性和完整性。不要通过关闭 `verify_peer` 或忽略证书错误来规避验证失败。

#### `tls_ca_file` 的路径和用途

- 路径是**运行 `dms-cron` 的 Linux 服务器本地文件系统路径**，不是 Qt 客户端配置，也不是证书文件夹。
- 文件内容应是签发 `tls_cert_file` 所配置服务端证书的 CA 证书（可公开分发的证书），不应是 `tls_key_file` 中的私钥。
- 当前示例配置为：

  ```json
  {
    "tls_cert_file": "/opt/dms/etc/tls/server.crt",
    "tls_key_file": "/opt/dms/etc/tls/server.key",
    "tls_ca_file": "/opt/dms/etc/tls/ca.crt"
  }
  ```

- cron 优先使用 `tls_ca_file` 加载信任 CA；未配置时会回退尝试使用 `tls_cert_file`。若服务端证书由独立的本地 CA 签发，通常应明确配置 CA 路径，否则 cron 可能因证书链无法验证而失败。
- `tls_ca_file` 只用于 cron 到本机服务端的验证。Windows Qt 客户端仍需在 Windows 信任存储中信任签发服务器证书的 CA；修改服务器上的这个路径不会自动更新客户端的信任。
- 当前服务端证书的 SAN 需包括 cron 连接用的 `127.0.0.1`，同时也要包括 Qt 客户端实际访问的 IP 或 DNS 名称。

#### 更换证书的步骤

**只更换服务端证书，CA 不变：**

1. 用现有 CA 为服务端签发新证书，并生成对应私钥。确保证书 SAN 同时包含 `127.0.0.1` 和客户端使用的服务器地址。
2. 将新文件安全放到服务器，更新 `/opt/dms/etc/config.json` 中的 `tls_cert_file` 和 `tls_key_file`。私钥应限制读取权限，不得分发到客户端。
3. 先备份配置和旧证书，再重启服务并检查状态：

   ```sh
   sudo systemctl restart dms-server.service
   sudo systemctl status dms-server.service
   ```

4. 手动运行一次 cron，验证内部 TLS 请求成功：

   ```sh
   sudo systemctl start dms-cron.service
   sudo systemctl status dms-cron.service
   ```

   成功时 oneshot 服务会显示 `status=0/SUCCESS`（随后通常回到 `inactive (dead)`），这表示任务已经正常结束。
5. 确认 Qt 客户端仍信任该 CA，并能通过服务器地址连接。

CA 没有变化时，`tls_ca_file` 通常不需要更换。

**更换签发 CA：**

1. 将新 CA 的公钥证书放入服务器受限维护目录，例如 `/opt/dms/etc/tls/ca.crt`，并把 `config.json` 的 `tls_ca_file` 更新为其绝对路径。
2. 使用新 CA 签发新的服务端证书，并按上述步骤更新 `tls_cert_file`、`tls_key_file`。确保证书 SAN 覆盖回环地址和客户端地址。
3. 把新的 CA 证书安装到每台 Windows 客户端的受信任根证书存储；服务器上的 `tls_ca_file` 不会替客户端完成此步骤。
4. 重启 `dms-server`，运行一次 `dms-cron.service`，再分别验证 Qt 客户端连接和 cron 任务成功。
5. 若需过渡期同时支持新旧 CA，应先让相关验证端信任新 CA，再切换服务端证书；确认所有客户端已更新信任后，再移除旧 CA 信任。

CA 证书是公钥证书，可以分发给客户端；服务端私钥必须保密。证书文件更新后应保留回滚所需的旧证书和配置备份，并在整个切换期间保持 TLS 校验开启。

## 6. 技术实现

### 6.1 组件

- **DMS Server**：C++20、Boost.Asio/Beast、OpenSSL、nlohmann-json，提供 HTTPS API、认证、权限检查、文件存储、版本和锁。
- **DMS Cron**：处理待审批删除记录，并通过 loopback HTTPS 请求通知服务端刷新索引。
- **Qt Client**：Qt 6 Widgets + Network，调用 API、展示文件树、管理本地文件选择和编辑流程。
- **Core tests**：覆盖权限继承/并集、保存策略、密码哈希、配置解析、待审批删除和文件树索引等基础行为；E2E 测试覆盖登录、列表、上传、重命名和删除。

### 6.2 常用 API

| API | 用途 |
|---|---|
| `POST /api/login` | 登录并取得 bearer token |
| `GET /api/admin/users` | 管理员读取用户清单（仅返回 ID、用户名、组、管理员/启用状态；不返回口令材料） |
| `POST /api/admin/users` | 管理员新增用户，服务端校验输入并计算密码哈希 |
| `PUT /api/admin/users/{id}` | 管理员改名、改组、变更管理员或启用状态 |
| `POST /api/admin/users/{id}/password` | 管理员重置其他用户密码并撤销其会话 |
| `DELETE /api/admin/users/{id}` | 管理员删除其他用户及精确匹配的个人 ACL |
| `GET /api/admin/groups` | 管理员读取可分配的组名 |
| `GET /api/admin/group-management` | 管理员读取组 ID、成员数及是否有 ACL 引用 |
| `POST /api/admin/groups` | 管理员创建组 |
| `PUT /api/admin/groups/{id}` | 管理员改名并同步精确匹配的组 ACL 主体 |
| `DELETE /api/admin/groups/{id}` | 删除没有成员且没有 ACL 引用的组 |
| `GET /api/admin/permissions` | 管理员读取权限规则、有效主体和 CSV 版本号 |
| `PUT /api/admin/permissions` | 管理员校验版本号并原子更新完整权限表 |
| `GET /api/list?path=...` | 列出当前用户可读的子节点及元数据、版本数、锁持有者和保存策略（`save_mode`；目录自身策略为 `directory_save_mode`） |
| `POST /api/file/open` | 打开文件并申请编辑锁；需"写"权限才能取得锁，无"写"权限或已被他人持有时返回只读状态 |
| `POST /api/file/heartbeat` | 以 `{"paths":[...]}` 批量续期；返回成功和失效路径 |
| `POST /api/file/close` | 释放当前用户持有的锁 |
| `POST /api/file/request-edit` | 向在线客户端发布编辑请求消息 |
| `GET /api/notifications` | 取出当前登录会话的临时通知 |
| `POST /api/logout` | 注销会话并释放该用户持有的编辑锁 |
| `GET /api/file?path=...` | 下载当前文件 |
| `GET /api/archive?path=...` | 流式生成该目录的 tar 归档，仅包含用户可读项目 |
| `PUT /api/file?path=...` | 在编辑锁有效且具备写权限、`If-Match: "rev_N"` 与当前版本一致时保存已打开文件 |
| `POST /api/upload?path=...&name=...` | 按上传权限导入本地文件并建立版本 |
| `POST /api/upload-directory?path=...` | 按上传权限创建文件夹上传所需目录 |
| `GET /api/upload-policy` | 返回当前会话对应的有效扩展名白名单 |
| `GET /api/file/versions?path=...` | 读取版本历史 |
| `POST /api/rename` | 具备重命名/移动权限时移动文件或目录；任何被移动路径存在活动锁时拒绝 |

除登录和内部刷新 API 外，API 请求需要有效的 bearer token。

### 6.3 文件和版本存储

- 当前文件存放在 `/opt/dms/filestore/<逻辑路径>`。
- 版本存放在 `/opt/dms/version_store/<逻辑父目录>/<文件名>/rev_N.<扩展名>`。
- `/opt/dms/etc/file_metadata.json` 记录文件创建者元数据。
- 服务启动时会将文件元数据加载到进程内只读快照；元数据变更先同步原子写回 JSON，再发布新快照。运行期间直接手工修改该 JSON 不会立即生效，需重启服务。
- `/opt/dms/.http-tmp` 暂存流式 HTTP 请求体和临时归档；由服务端创建并设为仅服务账号可访问，正常处理完成后清理。
- 审计日志写入 `/opt/dms/logs`。
- 待审批删除记录位于文件库之外的 `/opt/dms/admin/pending_delete.csv`，只应授权给受信任的系统操作者。获准编辑者可批准递归删除目录。

## 7. 构建、部署与运行

### 7.1 Linux Server

Ubuntu/Debian 安装依赖并构建：

```sh
sudo apt-get install build-essential cmake libboost-system-dev libssl-dev nlohmann-json3-dev libsqlite3-dev
cmake -S server -B server/build -DCMAKE_BUILD_TYPE=Release
cmake --build server/build --parallel
ctest --test-dir server/build --output-on-failure
sudo cmake --install server/build --prefix /opt/dms
```

服务端所有 target 启用 `-Wall -Wextra -Wpedantic -Wshadow -Werror` 和 RELRO/NOW 链接保护，并以 PIC 构建。可用 `-DDMS_SANITIZE=ON` 开启 ASan/UBSan；若系统安装了 `clang-tidy`，构建会应用仓库 `.clang-tidy` 中的 `bugprone-*` 和 `cert-*` 检查。E2E 测试需要 Python 3 和 curl。

首次部署时，将 `etc/upload-allowlist.txt` 和 `etc/upload-denylist.txt` 放入 `/opt/dms/etc/`，并确保服务账号可读、仅系统操作者可写；服务端缺少这两份策略文件时会拒绝启动。部署其他配置文件时不要覆盖现有生产配置。修改 server `config.json` 或扩展名策略后重启服务：

```sh
sudo systemctl restart dms-server.service
sudo systemctl status dms-server.service
```

#### 使用专用系统账号部署

部署脚本从自身位置定位服务端源码；例如源码放在 `/home/dms-management` 时，`server/deploy.sh` 即可直接运行。`config.json` 中的 `root` 必须为 `/opt/dms`，运行配置与业务数据位于该目录。先准备有效的 `/opt/dms/etc/config.json`、权限表和上传策略，再以 root 执行：

```sh
sudo /home/dms-management/server/deploy.sh
systemctl status dms-server.service dms-cron.timer
```

脚本检查构建依赖（包括 SQLite 3.31+ 开发库）但不会自动安装；缺少依赖时会在停止现有服务前失败。Debian/Ubuntu 缺少依赖时可运行：

```sh
sudo apt-get install build-essential cmake libboost-system-dev libssl-dev nlohmann-json3-dev libsqlite3-dev
```

部署时脚本会检查 `/opt/dms/etc/tls/` 中是否已有 `server.crt`、`server.key` 和 `ca.crt`。三者齐全时保留并跳过复制；三者都不存在时，从源码同级的 `tls/` 安装这三个运行文件，设置服务账号所有权及私钥 `0600` 权限。CA 私钥 `ca.key` 不会复制到服务器。若目标目录中只有部分文件，脚本会在停止服务前中止，避免混用证书和密钥。TLS 证书源文件是本机开发产物且由 `.gitignore` 排除；使用新克隆的源码部署时，若目标端也没有证书，需先运行 `./generate_tls.sh` 生成它们。部署脚本不会改写 `config.json`，须单独确认其中 TLS 路径和客户端 CA 信任已配置。

脚本创建无登录的系统用户和同名组 `dmsm`，将 `dms-server`、审批 cron 和每日 timer 安装为系统级 systemd 单元，并以 `dmsm` 身份运行。程序和 unit 文件由 root 管理；`/opt/dms` 下必要的数据、配置和运行目录归 `dmsm` 所有。已有文件库、版本、日志、配置和审批目录会保留内容，脚本会递归迁移这些目录的所有权，因此大文件库首次迁移可能需要较长时间。配置文件不会从模板覆盖；配置维护需通过 `sudo`。脚本要求配置及策略文件已经存在，且拒绝相关运行目录为符号链接。

如果旧的 `systemctl --user` 服务或 cron 任务仍在运行，先以旧服务账号执行 `systemctl --user disable --now dms-server.service dms-cron.timer dms-cron.service`，再运行脚本；脚本也会检查 PID/审批锁，发现仍有进程持锁时会中止。配置的 TLS 证书、私钥和 CA 文件应放在 `/opt/dms` 下供 systemd 沙箱读取；不要把私钥放进源码目录。部署后可用 `sudo systemctl restart dms-server.service` 重启服务，`sudo systemctl start dms-cron.service` 手动处理审批队列。

### 7.2 Windows Qt Client

自己用qt软件把client文件夹导入，编译一下。稍许错误自己排查一下。

#### Linux Qt Client

Debian/Ubuntu 桌面环境需要 Qt 6 开发包和对应的 Qt 平台插件：

```sh
sudo apt-get install build-essential cmake qt6-base-dev qt6-qpa-plugins qt6-wayland
cmake -S qt-client -B /tmp/dms-qt-client-build -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/dms-qt-client-build --parallel
sudo cmake --install /tmp/dms-qt-client-build --prefix /opt/dms/client
/opt/dms/client/bin/dms-qt-client
```

客户端连接配置安装在 `/opt/dms/client/bin/server-connection.json`；按服务端监听地址、端口和 TLS 设置修改该文件。图标和背景资源可选，缺少时客户端仍可运行。

使用安装了 Qt 6.4+ 与匹配 MSVC kit 的 Developer PowerShell：

```powershell
cmake -S qt-client -B qt-client/build `
  -DCMAKE_PREFIX_PATH="C:\Qt\6.x.x\msvc2022_64"
cmake --build qt-client/build --config Release
```

Qt build 输出目录会带有 `server-connection.json`。发布时将该 JSON 与 exe 一起分发，并确保配置中的 TLS 地址与证书一致。
Windows CMake 目标使用 GUI 子系统，构建的 exe 不附带控制台窗口。

### 7.3 备份建议

定期备份 `config.json`、`users.sqlite`、`users.sqlite.migrated`、`permissions.csv`、`permissions-admin-backup.csv`、`upload-allowlist.txt`、`upload-denylist.txt`、`/opt/dms/admin/pending_delete.csv`、TLS 证书/CA、TLS 私钥、`filestore` 和 `version_store`。备份时先停止服务；若存在 `user-acl-transaction.json` 或 `user-acl-*` 事务文件，也一并保留，不要手动删除。账户数据库与权限 CSV 应从同一时间点备份；保护备份中的密码哈希、TLS 私钥和内部 refresh token，采用受限访问和加密存储。恢复时先停止服务，再恢复一致的数据集，并检查文件所有者与权限。

## 8. 代码入口索引

- 服务端 API 路由、权限、锁、版本冲突和上传逻辑：[`server/src/server_api.cpp`](./server/src/server_api.cpp)
- 服务端 HTTP/TLS 会话与监听器：[`server/src/server_http.cpp`](./server/src/server_http.cpp)
- 服务端运行时锁/通知状态和文件监控：[`server/src/server_internal.hpp`](./server/src/server_internal.hpp)、[`server/src/server_runtime.cpp`](./server/src/server_runtime.cpp)
- 服务端进程启动、TLS 初始化和信号处理：[`server/src/server_main.cpp`](./server/src/server_main.cpp)
- 用户、组和 SQLite 账户存储：[`server/src/user_store.cpp`](./server/src/user_store.cpp)
- 文件锁分片锁实现与存储索引类型：[`server/include/dms/storage.hpp`](./server/include/dms/storage.hpp)、[`server/src/storage.cpp`](./server/src/storage.cpp)
- 上传扩展名策略模板：[`server/etc/upload-allowlist.txt`](./server/etc/upload-allowlist.txt)、[`server/etc/upload-denylist.txt`](./server/etc/upload-denylist.txt)
- CSV 权限规则解析和匹配：[`server/include/dms/permission_provider.hpp`](./server/include/dms/permission_provider.hpp)、[`server/src/permission_provider.cpp`](./server/src/permission_provider.cpp)
- Qt 客户端共享辅助函数：[`qt-client/src/main_window_internal.h`](./qt-client/src/main_window_internal.h)
- Qt 客户端网络、会话、树、文件、菜单、版本和通知：[`qt-client/src/main_window_network.cpp`](./qt-client/src/main_window_network.cpp)、[`qt-client/src/main_window_session.cpp`](./qt-client/src/main_window_session.cpp)、[`qt-client/src/main_window_tree.cpp`](./qt-client/src/main_window_tree.cpp)、[`qt-client/src/main_window_files.cpp`](./qt-client/src/main_window_files.cpp)、[`qt-client/src/main_window_menu.cpp`](./qt-client/src/main_window_menu.cpp)、[`qt-client/src/main_window_versions.cpp`](./qt-client/src/main_window_versions.cpp)、[`qt-client/src/main_window_notifications.cpp`](./qt-client/src/main_window_notifications.cpp)
- 用户管理窗口：[`qt-client/src/main_window_user_management.cpp`](./qt-client/src/main_window_user_management.cpp)
- 组管理与权限窗口：[`qt-client/src/main_window_group_management.cpp`](./qt-client/src/main_window_group_management.cpp)、[`qt-client/src/main_window_permission_management.cpp`](./qt-client/src/main_window_permission_management.cpp)
- 连接配置模板：[`server/etc/server-connection.json`](./server/etc/server-connection.json)
- 基础测试与端到端测试：[`server/tests/core_tests.cpp`](./server/tests/core_tests.cpp)、[`server/tests/e2e.sh`](./server/tests/e2e.sh)
