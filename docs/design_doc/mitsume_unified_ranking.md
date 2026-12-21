# Mitsume で Mozc の文脈判断を強化する

Windows x64 と macOS の Mitsume Nano 同梱開発版で利用できる。入力補助の独立した設定で、同梱版の既定はオン。保存キーは `use_mitsume_unified_ranking` を維持する。ライブ変換のオン・オフにかかわらず最初の変換表示に適用する。自動変換が有効な間は停止する。Zenz ライブ補正の設定とは独立している。

対象はかなと長音、かなの間にある同一幅の数字1組（3桁以内）で、全体が64文字以内の読み。

## 変換経路と採点の分担

「ここではねる」を「ここで｜跳ねる」と「ここでは｜寝る」のどちらに変換するかを考える。Mozc は読みと表記の対応、文節境界、各文節の候補を保持する。Mitsume は「ここで跳ねる」「ここでは寝る」という全文の表記を左文脈とともに評価する。採用する境界と候補 ID は Mozc 側で決まる。

```mermaid
flowchart TD
    S["Session の入力判定"]
    subgraph Mozc["Mozc サーバー"]
        L["辞書からラティスを構築"]
        L --> N["予測・履歴の反映"]
        L --> P["別経路の列挙"]
        N --> R["MitsumeRanking<br/>候補の準備"]
        P --> R
        R -->|"経路を保持"| F["経路の選択と検証"]
        F --> B["Mozc の変換結果"]
    end
    S -->|"対象の入力"| L
    S -->|"対象外"| O["通常変換"]
    O --> B
    R -->|"表記と左文脈"| W["Mitsume Nano<br/>別プロセス"]
    W -.->|"間に合った得点"| F
    B -->|"ライブ補正時"| Z["Zenz"]
    Z --> C["候補操作・確定"]
    B --> C
    C --> H["Mozc の学習履歴"]
    H -.->|"次回の照合"| N
```

図の実線は処理やデータの流れ、破線は後から利用できる情報を示す。Mitsume は表示可能な候補だけを比較する。採点によって新しい文字列を生成したり、Mozc の候補一覧に存在しない語を追加したりしない。

| 責務 | 実装の入口 |
|---|---|
| 入力条件を確認し、現在の要求だけを管理する | [Session の PrepareMitsume / TakeMitsume](../../src/session/session.cc) |
| 通常変換と同じ予測・後処理を適用し、ラティスを再利用する | [Converter の Alternatives](../../src/converter/converter.cc) |
| 候補表記と経路を対応づけ、採用前に検証する | [MitsumeRanking の Prepare / Finish](../../src/engine/mitsume_ranking.cc) |
| 非同期の要求と応答を管理する | [AsyncWorker](../../src/mitsume/worker.cc) と [Windows の通信処理](../../src/mitsume/nano_win.cc)、[macOS の通信処理](../../src/mitsume/nano_process.cc) |
| 採点を適用できない場合に通常変換を実行する | [EngineConverter](../../src/engine/engine_converter.cc) |

## 入力と非同期応答の順序

入力中に候補を準備し、初回変換の時点で使える得点だけを一度取り出す。次の図は対象の入力について、Zenz の表示保留を使わない場合を示す。

```mermaid
sequenceDiagram
    participant S as Session
    participant E as Mozc 変換エンジン
    participant A as AsyncWorker
    participant W as Mitsume Nano
    S->>E: 入力中に候補経路を準備
    E-->>S: 経路と採点用の表記
    S->>A: Submit
    A-->>S: 要求番号を返す
    A->>W: 表記と左文脈を送信
    Note over S,A: 次の入力で古い要求を破棄
    opt 応答が間に合う
        W-->>A: 得点を返す
    end
    Note over S: Space またはライブ変換の通知
    S->>A: 入力が一致する場合に Take
    A-->>S: 取得済みの応答または空
    S->>E: 初回変換
    alt 応答と経路が有効
        E-->>S: 選択した経路
    else 未着・無効・検証失敗
        E-->>S: 通常変換結果
    end
    Note over S: 初回結果を表示し、必要に応じて Zenz ライブ補正へ
```

- **入力中**　候補準備は入力スレッドで行う。推論は非同期で進める。比較できる表記が2件未満なら採点を依頼しない。
- **初回変換時**　読み、左文脈、フォーカスや入力欄の状態を再確認する。入力が変わっていれば要求を破棄する。`Take` は未着でも待たずに要求を消費する。取得後も変換オプション、履歴、固定候補の有無などを確認する。
- **表示後**　遅れて届いた得点で候補を動かさない。古い Zenz のタイマー通知は入力編集として扱わず、Zenz 自身の世代チェックで退ける。現在の Mitsume 要求や初回 Space の状態を保持する。

## 採点候補の準備と文節境界の復元

Mozc の通常変換を先頭に置き、同じラティスから `NBestGenerator` で最大16経路を調べる。読み全体に対応する経路から、通常変換を含めて異なる表記を最大8件に絞る。文節候補の全組み合わせを列挙せず、1回の推論で比較する量を制限する。

同じ表記なら既存の文節境界を優先し、境界の優先度が同じなら Mozc のコストが低い経路を残す。コストはこの重複整理に使う。採点時はモデルの順方向・逆方向・文脈の得点を使い、尺度の異なる Mozc のコストを再加算しない。

| 採点前の条件 | 処理 |
|---|---|
| 元の文節のまま表記できる | 既存候補の位置を記録する。境界を復元しない |
| 保護対象の範囲を分断する | その境界を除外する |
| 数字の表記調整、履歴の保護、再分割などの確認が必要 | 先に復元して表示できる表記を確定する。復元できない境界だけを除外する |
| 採点表記の維持と再分割の不要性を確認できる | 採用を検討する段階まで復元を遅らせる |

次の図は、有効な採点結果を受け取った後の `Finish` の判断を示す。**通常経路をそのまま採用する場合**と、**通常変換をやり直すをやり直す場合**を区別する。

```mermaid
flowchart TD
    A["得点順に経路を検討"] --> B{"通常経路を維持？"}
    B -->|"はい"| C["通常経路をそのまま採用"]
    B -->|"いいえ"| D{"復元が必要？"}
    D -->|"既存・復元済み"| E["位置・境界・全文の検証"]
    D -->|"はい"| F{"復元結果"}
    F -->|"失敗"| G["通常変換をやり直す"]
    F --> H{"復元した候補を<br/>選択可能？"}
    H -->|"いいえ"| A
    H -->|"はい"| E
    E -->|"不一致"| G
    E -->|"一致"| I["検証した候補列を反映"]
```

境界の復元では同じ語彙ノードで制約付きの最良経路を解き、リンクと累積コストを戻す。通常変換と同じ予測・後処理を通し、保護対象の範囲と候補を照合する。同じ境界の復元結果は要求内で共有する。復元を保留した経路がなければ、準備が終わった時点でラティスを解放する。

この区別は [境界復元の試験](../../src/engine/mitsume_ranking_test.cc)、[実辞書を使う履歴・助数詞の試験](../../src/engine/mitsume_conversion_test.cc)、[古い通知と初回 Space の試験](../../src/session/session_test.cc) で確認できる。

## Zenz との併用

初回変換と表示後の補正を独立して設定できるため、候補の選択だけを強化する使い方と、追加のライブ補正まで行う使い方を選べる。最初に表示する Mozc の変換結果には、間に合った Mitsume の採点が既に反映されている。Zenz はその後にライブ補正を行う。補正の表示を取り消すと保存していた Mozc の結果に戻る。Zenz 待ちの表示を保留する設定もこの順序を変えない。手動変換では Zenz の待ち時間を追加しない。

文頭で確認できた空の左文脈は採点に使える。Zenz の左右両方に空文字列が明示された場合は、周辺文字列の利用を禁止した入力と区別するため、クライアントが空の範囲と選択なしを確認したときだけ `Context.verified_empty_surroundings` を送る。通常の左文脈が明示的に空で、通常の右文脈にも文字がないことを Session が照合する。Zenz 用の値はそのまま維持する。確認情報がない旧クライアントや IMM32 経由では従来どおり両側の明示的な空を拒否する。Zenz 専用の文脈を要求しない場合は、通常の左文脈だけで従来どおり判定する。

macOS では文書長、選択開始位置、選択長がすべて 0 のときだけ空の範囲を確認する。Windows では通常の TSF 読み取りで選択文字列が空であり、通常と拡張の両方で入力欄の属性を取得でき、保護対象でなく、変換中でなく、左右の取得結果がともに空の場合に限る。確認のために本文を追加取得しない。

TSF が未確定文字列を左文脈に含めて返す場合、直前に画面に出ていた文字列と照合する。Zenz 待ちで表示を保留している間は保留中の表示、補正を表示した後は補正結果を使う。照合できた場合に限り、入力開始時の左文脈を引き継ぐ。表示保留中の初回 Space は変換結果を表示する。Mitsume の応答が間に合ったかどうかで、候補一覧を開く操作には切り替えない。

## 文節履歴と順位の保護

Mozc が文節履歴を照合するとき、各候補について今回の文脈にも一致したかを記録する。履歴による並べ替えは従来どおりスコアと時刻を使う。履歴で実際に配置した候補には、元から同順位だった場合も含めて次の区別を残す。

- 読みと表記だけの一致（Current）は元の順位に反映済みなので、再加点せずに Mitsume の比較対象に含める。例えば、別の文で学習した「取る」より「写真を撮る」の評価が最も高ければ「撮る」が先になる。
- 前後の文節や単独文節としての変換（Single）など、具体的な文脈が一致した場合は、2位以下を含めてその位置を守る。「写真を｜取る」と選び直して左文節との組み合わせが学習されれば、次の同じ文脈で「取る」を保護する。
- 「車｜一｜代」のように数詞の向こうにも文節があるとき、直前の「一」だけの一致（L）や、直前が数詞という条件だけの一致（LN）は元の順位に反映し、Mitsume による比較を許す。「車｜一」まで一致する履歴（LL）があれば「代」の位置を守る。「スマートフォン｜一」には、その保護を引き継がない。右側の数詞にも同じ原則を使う。数詞の先に文節がない場合は従来の照合を維持する。
- ほかの文脈が一致した場合も保護を優先する。照合には文節全体と内容語の両方を使う。履歴の由来が分からない候補や、他の保護条件がある候補は動かさない。

Mozc の履歴による順位と最終利用時刻の計算、保存キー、記録形式は変わらない。この区別は現在の照合結果だけを示す。過去の確定操作の種類を復元するものではない。履歴の削除や Undo に使う属性は元候補に維持する。

確定した学習履歴と、カーソル位置から得た左文脈は別の入力である。履歴による保護がなくても、左文脈が変われば Worker の点数は変わる。比較試験では左文脈を固定し、同じ応答を使って履歴だけを変える。

確定や取り消しの結果を一貫させるため、学習には既存の Mozc の確定処理だけを使う。並べ替え自体は明示訂正を示す `RERANKED` を付けない。選択・クリック・削除・Undo に別の ID 表を持たせない。新しい学習ファイルや旧実験版履歴の移行はない。

## 信頼境界と残る確認

- SEC-001〜009、014、016。既存のサーバーから、設定が有効で採点条件を満たしたときだけインストール先のWorkerを子プロセスとして起動する。TIPは遅延コマンドに現在のフォーカス世代とプライベート指定を添える。追加の文書読み取りは行わない。Workerの実行パスはサーバーのインストール先と実行モジュールの照合に基づく。パイプの両端を親が準備し、継承ハンドルを限定し、専用ジョブで管理する。起動・通信・形式検査に失敗したら通常変換を継続する。
- SEC-010、011、013。シークレット、プライベート、非通常欄、学習制限、フォーカス不一致などで使用しない。入力中の読みはサーバー内で長さと種類を検査する。左文脈は既存のフィルターを通した末尾最大24文字に限る。候補は表示表記のみを最大8件渡す。変換対象の読み、右文脈、ユーザー辞書の登録内容、個人履歴のレコードは渡さない。候補には通常の変換履歴に基づく順序や入力に由来する情報が含まれ得る。外部通信と入力ログは追加しない。応答は表記の生成やコマンド実行には使わない。
- SEC-013。返答のサイズ、プロトコル版、要求ID、候補列、件数、得点の有限性を検査する。サーバーが受け取るのは候補ごとの得点だけであり、適用する候補はサーバー内で保持したものに限る。
- SEC-015、017〜020。一般配布向けの判断は保留。Windowsでのサンドボックス内起動、署名・実体・ACL・ライセンス、障害時の回復と終了、同一フォーカス内で外部編集された場合の遅延コールバック、実機のIME操作・遅延・精度、MSIの検証が必要。準備スクリプトでのファイル照合は実行時の署名やACLの検証を代替しない。標準MSIへのモデル追加、任意モデル指定、独自の個人学習は範囲外。

## ビルドと確認

Mozc が候補経路を用意するため、Worker は Mitsume の文字言語モデルによる直接採点だけを行う。`DirectRuntime` は Nano の `config.json`、`vocab.json`、`model.safetensors` を開き、上流の語彙・共有言語モデル・順方向と逆方向のバッチ評価を使う。候補生成用の `lexicon.dict` と `english.dat` は読み込まず、同梱もしない。Mozc の辞書、履歴、候補の選択規則、通信形式（V2）は従来どおり。

### 設定と更新

同梱版のビルド条件を ConfigHandler でも参照し、未設定時と設定初期化時にオンを適用する。通常版とリクエスト用の protobuf の既定値はオフのまま。旧版でオフにすると値が削除されたため、未設定と区別できない。更新後はオフも明示的に保存する。通常版で設定欄を非表示にした場合は、他の項目を保存してもこの値を変更しない。

### Worker の再ビルド

[build_worker.py](../../tools/mitsume/build_worker.py) が [mitsume-engine](https://github.com/sizumita/mitsume-engine) とそのサブモジュール [ggml](https://github.com/ggml-org/ggml) のコミット、[Nano](https://huggingface.co/sizumita/mitsume-v1-nano) の版と5ファイルの SHA-256 を固定する。ローカルの Git オブジェクトから一時ディレクトリに展開するので、チェックアウト中の変更や旧実験用の Rust パッチは取り込まない。上流の作業ツリーは変更しない。

Windows x64 の開発者用 PowerShell で、Mozkey リポジトリのルートから実行する。Git、Python 3、Rust の MSVC ツールチェーン、CMake、Visual Studio の C++ ビルドツールが必要。初回は新しいディレクトリに依存ソースを準備する。既に固定コミットと Cargo の依存キャッシュがあれば準備を省略できる。

```powershell
$engine = "$HOME\dev\mitsume-worker-src"
git clone https://github.com/sizumita/mitsume-engine.git $engine
git -C $engine checkout --detach 0aa24b877a9fb38aed7cc577715f8633f8ad75d5
git -C $engine submodule update --init -- third_party/ggml
cargo fetch --locked --manifest-path "$engine\Cargo.toml"
```

Nano はリビジョン `5a215cb9b37b307a8c61a879e15b4e9a82296b9a` の上記3ファイル、`LICENSE`、`README.md` を用意する。出力先には未使用のファイル名を指定する。

```powershell
python .\tools\mitsume\build_worker.py `
  --engine $engine `
  --nano "$HOME\dev\mitsume-models\mitsume-v1-nano-5a215cb9" `
  --licenses .\licenses `
  --output .\mozkey_mitsume_worker_direct_v2.exe
```

一時コピーの `mitsume-ggml/src/lib.rs` に [direct.rs](../../tools/mitsume/direct.rs) を追加し、[mozkey_mitsume_worker.rs](../../tools/mitsume/mozkey_mitsume_worker.rs) を `src/bin/` に置く。Windows の Advapi32 はリンク引数で指定する。上流の `Cargo.lock` を使い CPU 版を `--offline --locked --release` でビルドし、辞書を含まない環境で起動・連続採点の試験まで通ったバイナリを出力する。ggml の CPU 最適化やツールチェーンによってバイナリや浮動小数点演算に差が出るため、採点の完全一致は同一環境で比較する。

### Windows での同梱

Nano 同梱の Windows x64 開発用 MSI（`--define=mozkey_mitsume_nano=1`）では、辞書を必要とする旧 V2 Worker の混入を防ぐため、ビルド入力を `src/win32/installer/mitsume/mozkey_mitsume_worker_direct_v2.exe` とする。同じディレクトリの `nano/` には上記3ファイルと LICENSE、README.md を、`licenses/` には上記の新規出力ディレクトリの3ファイルを置く（エンジン、ggml、Mitsume-notices.txt）。インストール後の名前は `mozkey_mitsume_worker.exe`。標準 MSI には同梱しない。

候補の準備は入力スレッドで行うため、途中入力の処理時間とラティスを保持する期間は実機でも計測する。固定入力によるセッション試験では、稼働中の TSF、実際のキー間隔、Zenz の実応答、Windows 上のプロセス起動を網羅しない。

### 配布物の表記

[Third-party notices](../../THIRD_PARTY_NOTICES.md) を参照。Worker のビルドに使う Cargo のキャッシュに、固定版 Cargo.lock の各 .crate が必要。通常の cargo fetch --locked で取得できる。依存更新時にはロックの差分とライセンス条件を確認し、notices.py の検査とテストも更新する。macOS の検証はステージング済みの一覧と配布物を照合する。Windows では MSI 展開後に licenses/ の3ファイルをビルド出力と照合する。

### macOS

開発機と同じ CPU 用の PKG を作る。既存の macOS 用 Mozkey ビルド環境に加え、ネイティブの Rust と Cargo、CMake が必要。Apple Silicon では Rosetta を介さずに実行する。最初にリポジトリのルートで実行する。

```zsh
python3 tools/mitsume/stage_macos.py
python3 -m unittest discover -s tools/mitsume -p test_macos.py
cd src
mozkey_bazel_flags=(--config=oss_macos --config=release_build --macos_cpus="$(uname -m)"
         --define=macos_mitsume_runtime=1 --define=MOZKEY_INSTALLABLE=1)
bazelisk test "${mozkey_bazel_flags[@]}" --test_output=errors \
  //mitsume:nano_process_test //mitsume:worker_test \
  //engine:mitsume_ranking_test //engine:mitsume_conversion_test \
  //session:session_test //mac:mozc_imk_input_controller_test
bazelisk build "${mozkey_bazel_flags[@]}" //mac:package //mitsume:nano_process_test
python3 ../tools/mitsume/verify_macos.py bazel-bin/mac/Mozc.pkg \
  bazel-bin/mitsume/nano_process_test
```

- 初回に GitHub、Hugging Face、Cargo からビルド用の依存ファイルを取得する。Git とモデルのキャッシュは `~/Library/Caches/mozkey-mitsume-inputs`。準備済みなら `stage_macos.py --offline` で取得を省略できる。Bazel の依存取得は別途必要。
- Windows と同じ固定版の直接採点 Worker を CPU 用にビルドする。Apple Silicon では ggml が指定する KleidiAI v1.32.0 の固定コミットを展開し、一時コピーの CMake から参照する。上流の Rust と CPU 選択、モデル、採点規則は変えない。アーキテクチャ間での得点のビット一致は前提としない。
- `macos_mitsume_runtime=1` で同梱を選択する。標準版は配布物から除外し、以前のインストールで残った Worker も起動しない。既に設定がオンなら同梱されていなくても設定画面から解除できる。
- Zenz も使う場合は[既存の手順](../../src/mac/installer/zenz_runtime/README.md)で資材を用意し、ビルドオプションに `--define=macos_zenz_runtime=1`、検証コマンドに `--zenz` を追加する。Mitsume だけの PKG では同梱 Zenz を使えない。
- `MOZKEY_INSTALLABLE=1` は既存のバージョン・インストール先検査を使う。省略時はインストール拒否用の PKG になる。上記の検証コマンドはインストール可能な構成を検査する。ビルドも検証もインストールを行わない。

#### 入力と実行の境界

IMK が文書長を 0 と報告し、空の選択範囲の位置が正の場合、カーソル直前の範囲だけを取得する。Mitsume は通常の上限、Zenz は事前要求の左側の上限を守る。取得後の選択位置が変化した場合、要求長に満たない場合や例外時は取得失敗とする。右側は不明のままとし、空文字列を設定しない。

IMK は未確定文字列のない時点で取得した通常の左文脈（最大20 UTF-16コード単位）を同じクライアントの変換中だけ再利用する。文頭で選択がなければ、文書長が 1,000 UTF-16 コード単位を超えても本文を読まずに空の左文脈を使う。それ以外では従来の文書長制限を維持する。取得非対応のアプリや無効な範囲では採点を見送る。追加の本文取得や Zenz 専用文脈の流用はしない。フォーカス変更や Secure Event Input への移行時に無効化する。遅延ライブ変換は現在のフォーカス世代だけを送る。入力対象や履歴の制限、左文脈のフィルター、採点結果の採否は共通の Session が判定する。

SEC-001、002、004〜008、010、011、013、014、016 に関し、既存の IMK と Converter 間の通信を維持する。実行中の Converter のパスを確認し、システムにインストールされた Mozc.app の `Contents/Resources/MitsumeRuntime` 配下を使う。実行時のパス、所有者、モード、ファイル種別の確認とパッケージ検証時の署名・ハッシュ照合は別の検査。Worker の標準入出力には親子間の無名の Unix ソケットペアを使い、標準エラーは破棄する。ネットワークの待受や任意のモデルパス指定は追加しない。起動の応答期限は5秒、採点通信は往復1秒。推論を待つのは非同期スレッドだけで、初回変換に間に合わなければ通常変換を続ける。

#### 検証範囲

SEC-015、017〜020 に関し、検証スクリプトは展開した PKG の内部バージョン、インストール前チェック、CPU、署名、資材、連続採点を確認する。開発機向けのアドホック署名で、一般配布の署名・公証、ライセンス確認、別機種の動作試験は別途必要。インストール後はログアウト・ログインし、上記の src ディレクトリで次を実行する。

```zsh
python3 ../tools/mitsume/verify_macos.py --installed bazel-bin/mitsume/nano_process_test
```

このコマンドはインストール済みの資材を検査し、別プロセスから同じ Worker に採点を依頼する。採点の前に、実際の Converter の直下で Worker が稼働中かも確認する。以下の入力を試した直後に再実行し、`LIVE_CONVERTER_CHILD=OBSERVED` を確認する。`NOT_OBSERVED` は確認時点で検出できなかったこと、`UNAVAILABLE` は観測処理を実行できなかったことを示す。この観測は個々の変換での採点結果の採否までは示さない。

1. 「入力補助」で自動変換をオフ、Mitsume をオンにして適用する。最初は Zenz とライブ変換をオフにする。
2. TextEdit の新規文書で一度変換して起動を済ませる。続けて「しゃしんをとる」「きゅうかをとる」「くるま1だい」を入力し、末尾で少し間を置いて Space を押す。変換中に候補が勝手に入れ替わらないことを確認する。学習履歴などにより出力は変わる。
3. 「食事の」「川に架かる」をそれぞれ先に確定して「はし」を入力する。ライブ変換のオン・オフ、設定済みのブラウザでも同じ操作を行う。Zenz 同梱時は補正と補正の取り消しも試す。
4. ライブ変換をオンにし、Zenz ライブ補正のオン・オフそれぞれで、空の文書と既存文書の先頭に「あい」を入力する。右文脈の利用をオンにした場合も試す。
5. 変換途中で入力先を切り替え、古い候補が別の入力欄に出ないことを確認する。実機での変換結果だけから採点の有無は断定できない。実際の Converter による子プロセス起動、待ち時間、入力先ごとの Secure Event Input 通知と、同一フォーカス内で外部から文書が編集された場合の挙動は個別に確認する。
