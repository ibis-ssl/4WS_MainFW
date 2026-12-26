# 上位SBCからのFW更新

## Cubie A7ZからJ15で更新する

A7ZのSPI2とMainのJ15を接続し、[SPIの保守転送](../specs/common/atlas_spi.md#mainステア電源の保守転送)で更新する。MainはSPI対応のブートとA/Bアプリを組み合わせる。初回は[Mainの初回導入](#mainの初回導入)に従う。更新時はPCのOrion_CM4で `uv run --frozen --extra fleet python -m host.apps.atlas_update --machine-no 0 info` を実行する。ビルド、差分確認、書き込み、復旧方法は同リポジトリの `doc/firmware_update.md` に記載する。

- Mainでは `app_atlas_update` が停止条件と稼働CRCを検査する。SPIから移行すると `BOOT_REQUEST_SPI` と稼働スロットがバックアップレジスタに保存される。ブートの `boot_spi_update` はHSI 16 MHz、SPI2、DMA1のチャネル5・6を使い、PC6で転送長を判定する。J13用の `boot_uart_update` とFlashの処理を `boot_update` で共有する。
- 起動後に稼働側、サイズ、CRC32C、ビルドID、周辺起動成功が確認されると仮起動が確定される。起動中のスロット、ブート本体、設定領域は通常の更新対象に含めない。仮起動を手動で確定する場合はビルドし直さず、同じA/Bを指定する。
- ステアID 0はCAN1、ID 1と電源はCAN2を使う。消去応答がなくても未消去とは判断できない。Mainをリセットせずに給電を維持し、同じ基板と同じファイルで復旧する。CAN基板の書き込みが終わるまで他の更新、RTT、GUIを操作しない。

## Cubie A7ZからAtlas Subを更新する

`Script/build_atlas.ps1` の構成で、J15の[保守転送](../specs/common/atlas_spi.md#atlas-subの保守転送)を使う。対象はCAN1のAtlas Sub 1台に限定する。CAN2の0x204はC610に割り当てる。通常のSubの[ESC速度生値](received_data.md)は0x204、電圧は0x214、ボールセンサーは0x240で通知される。

PCでOrion_CM4の `cm4/firmware/atlas_sub_remote.py` を使い、info、plan、applyの順に実行する。Mainでは `app_sub_update` が送信完了を追跡し、調停で未送信になったフレームの再投入と応答照合を担当する。Subの更新中はステア更新と同じ駆動禁止と給電維持の条件を使う。消去後に失敗した場合は電源を維持し、同じ.asbで再開する。ASB1APP1と版・CRC、通常帰還の復帰を確認する。

## Radxa ZEROからのFW更新

ZEROのUART経路ではJ13を配線する。J13の配線は[保守UART](cm4_uart.md)、フレームと停止条件は[Atlasの更新仕様](../specs/common/atlas_firmware_update.md)を参照する。Radxaで実行するツールはOrion_CM4の `cm4/firmware/atlas_updater.py`。通常のブリッジを停止し、1台ずつ更新する。

## Mainの初回導入

STM32G474の512 KiB、DBANK=1が対象。全輪を浮かせて固定し、走行、充電、キックとRTTの操作を終了する。電源を安定させ、MainのUID、全輪の停止と指令電流0を確認する。既存Flashを退避する。デバイスを取り違えないように[ST-Linkの確認](stlink_recovery.md)を参照する。

```powershell
pwsh -File Script/build_atlas.ps1
$sn = Read-Host 'MainのST-Link番号'
STM32_Programmer_CLI -c port=SWD sn=$sn freq=1000 mode=HOTPLUG -r32 0x40022020 4 -u 0x08000000 0x80000 build/backup-before-install.bin
```

オプションレジスタのbit 22と退避の成功を確認する。以下は初回導入または復旧に限る。両スロットと起動記録が置き換えられる。

```powershell
STM32_Programmer_CLI -c port=SWD sn=$sn freq=1000 -w build/atlas-factory.bin 0x08000000 -v -rst
```

書込み照合後にRadxaから `info` でMainの状態4、スロット0、周辺起動1を確認する。通常のDebug／Release ELFと `Script/flash.ps1` はFlash先頭を使うため、A/B導入済みの機体には使わない。各スロットのデバッグ用ELFは `build/slot0/4WS_MainFW.elf` と `build/slot1/4WS_MainFW.elf`。起動済みのスロットに対応するシンボルを読み込む。

## 配置と運用

| 領域 | 先頭 | 内容 |
|---|---|---|
| ブート | 0x08000000 | 32 KiB。J15 SPI2とJ13 UART（PC0/PC1、AF8、1 Mbps）を使用 |
| A | 0x08008000 | 224 KiB、`build/slot0/app.bin` |
| B | 0x08040000 | 224 KiB、`build/slot1/app.bin` |
| 管理 | 0x08078000 | A、B、起動制御の順で各2 KiB |

次回からは両方のapp.binをRadxaに渡す。ブートと初回導入用BINは送らない。ステアと電源には各基板のアプリBINを使う。[ステア更新](steer_fw_update.md)と[電源更新](power_bringup.md)のCAN処理をRTTと共有する。同時に操作しない。

仮起動のままなら、状態とイメージを確認して同じアプリの確定を再試行する。周辺起動失敗時は出力を止め、再起動前に[基板別の失敗箇所](atlas_bringup.md#起動時の周辺基板リセット)を記録して原因を取り除く。J13の `error=2` だけでは基板や失敗段階は特定できない。Mainの更新中断時は30秒以上待ち、有効なスロットで起動したことを確認する。どちらでも起動できない場合はST-Linkで復旧する。CAN基板の更新中にMainをリセットしない。

## 版の確認とステアの更新方式

ステアの互換CAN更新では、停止指令の後にブート移行要求の送信結果が確認される。未送信が確定した場合は間隔を変えて再送する。完了した場合や8 ms以内に結果を取得できない場合はブートへの応答照会に進む。応答がなければ消去前に限り同じ対象へ移行要求を送り直す。移行要求は初回を含め最大12回で、ブートから応答がないまま消去は始まらない。

ステアのOFW制御要求では送信枠の結果が確認される。消去と全体確定は未送信が確定した場合だけ、2～12 msの間隔で初回込み最大5回まで投入する。送信済み、保留中、結果不明の場合は再投入せず、消去は10秒、全体確定は5秒で応答待ちが打ち切られる。その他のOFW制御要求の応答待ちは400～416 msとし、周期帰還との競合を避ける。C610には停止時に0 Aを指令する。C610からの周期帰還は継続する。

停止中に操作9で対象を選び、操作10で結果を取得する。Mainでは両スロットを個別に指定できる。管理情報とFlash本体のCRC32Cが検証される。Flashはメインループ1回につき最大1024バイトずつ照合する。スロット先頭から0x408にBID1、0x40CにビルドID（A/B共通のUnix秒）が入る。識別子のないイメージでは0が返る。通常の状態照会の世代番号とは別に扱う。電源はビルドIDとCRC32Cだけが取得される。

ステアのアプリが版照会に対応すると、ビルドID、CRC32C、容量とブートのOFW対応状況が取得される。従来ブートでも[従来方式](steer_fw_update.md)でアプリを更新できる。ブート本体はST-Linkで基板ごとに導入する。J13からブートを書き換える機能はない。

対応ブートへの操作11ではアプリ全体をRAMに格納し、CRC32C・ベクター・機種・ビルドIDを照合してから両バスに停止指令を送る。給電を維持したままCAN1のID 0またはCAN2のID 1へ896バイトずつ転送する。データフレームでは送信枠の完了フラグを確認して次の位置に進む。自動再送を無効にしたまま、未送信確定時または8 ms以内に完了を確認できない場合に同じ位置を再送する。通常は1～2 ms、再送は1～5 msの間隔を設ける。確定応答がない場合は書き込み済みの位置を確認し、未確定のブロックだけを再送する。フレームとブロックはそれぞれ初回を含め12回まで試行する。再起動後に対象のビルドIDとCRC32Cが一致すると完了する。更新に失敗した場合は停止と給電を維持し、同じ対象とイメージで復旧する。
