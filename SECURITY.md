# Security Policy / セキュリティポリシー

[English](#english) | [日本語](#日本語)

## English

### Supported versions

Security fixes are prioritized for the latest stable release published on
[Mozkey Releases](https://github.com/koyasi777/mozkey/releases).
Older releases and development builds are not guaranteed to receive backported
fixes. Reports affecting them are welcome, especially if the issue also affects
the latest stable release or the current `main` branch.

### Reporting a vulnerability

Please use GitHub's private vulnerability reporting feature on the
[Security advisories page](https://github.com/koyasi777/mozkey/security/advisories)
and select **Report a vulnerability**. Reports in Japanese or English are welcome.
Do not post vulnerability details, exploit code, or sensitive data in public
Issues, Discussions, or pull requests.

Where possible, include:

- Mozkey version or commit, OS version and CPU architecture.
- Package source, filename and SHA-256, if relevant.
- Affected component, prerequisites, and security impact.
- Safe reproduction steps and expected versus actual behavior.
- Sanitized logs or a minimal reproducer, if available.

Use synthetic input. Do not include real passwords, API keys, personal data,
private input history, or unrelated confidential information.
Only test systems and data you own or are authorized to test.

For Windows input or recovery issues, describe the input mode, the operation
and the observed error using synthetic examples. Older `query_of_death.log`
files can contain real input. Keep raw logs, profiles, dumps, candidate text,
reference text and personal paths out of reports. See the
[Windows security regression checks](docs/security/windows_security_checks.md)
for the limits of diagnostic filtering.

### Scope and handling

Reports may concern privilege escalation, sandbox or IPC boundary violations,
unsafe process or DLL loading, unintended disclosure or retention of input,
unexpected network communication, installer and update integrity, or bundled
third-party components. Ordinary conversion or usability bugs without security
impact should use the normal issue tracker.

The maintainer aims to triage reports privately, assess impact, and coordinate
fixes and disclosure with the reporter and relevant upstream projects where
appropriate. Security advisories and CVE requests will be considered when
appropriate. No fixed response or remediation deadline is promised.
Please coordinate disclosure before publishing sensitive technical details.

For the intended offline design and its verification limits, see
[Secure Offline Guarantee](docs/security/offline_guarantee.md) and
[macOS offline contract](docs/security/macos_offline_audit.md).
These documents and passing checks do not constitute a guarantee that no
vulnerabilities exist.

## 日本語

### サポート対象バージョン

セキュリティ修正は、[Mozkey Releases](https://github.com/koyasi777/mozkey/releases)
で公開されている最新の安定版を優先します。旧バージョンや開発版への修正の
バックポートは保証しません。ただし、それらに関する報告も歓迎します。
特に最新の安定版や現在の `main` ブランチにも影響する場合はご報告ください。

### 脆弱性の報告方法

[Security advisories](https://github.com/koyasi777/mozkey/security/advisories)
から **Report a vulnerability** を選択し、GitHub の非公開脆弱性報告機能を
利用してください。日本語・英語のいずれでも報告できます。
脆弱性の詳細、悪用コード、機密情報を公開の Issues、Discussions、Pull Request
に投稿しないでください。

可能な範囲で、以下の情報を添えてください。

- Mozkey のバージョンまたはコミット、OS のバージョン、CPU アーキテクチャ
- 関係する場合は配布元、パッケージのファイル名、SHA-256
- 影響を受ける機能、発生条件、セキュリティ上の影響
- 安全な再現手順、期待される動作と実際の動作
- 機密情報を除去したログや最小限の再現コード（用意できる場合）

検証には合成データを使用し、実際のパスワード、API キー、個人情報、非公開の
入力履歴、無関係な機密情報などを含めないでください。検証は自身が所有するか、
明示的な許可を得たシステムおよびデータに限ってください。

Windows での入力やセッション復旧の問題は、架空の入力例を使い、入力モード・
操作・エラー内容をお知らせください。旧版の `query_of_death.log` には実際の入力が
残っている可能性があります。ログの原本、プロファイル、ダンプ、実際の候補や
参考文、個人を特定できるパスは添付しないでください。診断ログで本文を
省く範囲は [Windows のセキュリティ検証手順](docs/security/windows_security_checks.md)
を参照してください。

### 報告対象と対応方針

特権昇格、サンドボックスや IPC の境界の侵害、不適切なプロセス起動や DLL の
読み込み、入力情報の意図しない漏えい・保存、意図しないネットワーク通信、
インストーラーや更新の完全性、同梱する第三者コンポーネントの問題などが
報告対象です。セキュリティ上の影響を伴わない変換や操作性の不具合については、
通常の Issues を利用してください。

メンテナーは非公開で報告を確認し、影響を評価したうえで、必要に応じて報告者や
関連する上流プロジェクトと修正・公開について調整する方針です。必要に応じて
セキュリティ勧告の公開や CVE の申請を検討します。一定期間内の返信や修正は
保証しません。機密性のある技術情報を公開する前に、公開時期の調整にご協力ください。

オフライン動作の設計と検証の限界については、
[Secure Offline Guarantee](docs/security/offline_guarantee.md) および
[macOS offline contract](docs/security/macos_offline_audit.md) を参照してください。
これらの文書や検証の成功は、脆弱性が存在しないことを保証するものではありません。
