# ST-Linkの接続を復旧する

WindowsでMainのRTT、SWD、FW書き込みが失敗したときに使う。作業は4WS_MainFWのルートで進める。**復旧の判定には対象MCUのUIDとRTTの応答を使う。** 仮想COMポートが見えていても、デバッグ側だけが応答しない場合がある。

## 1. 出力を止め、対象を確認する

走行・操舵・充電の操作を終了し、全輪停止を確認する。停止を確認できないときは駆動電源を切り離す。書き込みや照合が進行中なら、処理の終了を待つ。消去・書き込み中のエラーは失敗した段階とELFのパスを記録し、[書き込み失敗時の確認](#書き込み失敗時の確認)も読む。

RTT GUIで切断し、対象を使用中のVS Codeのデバッグセッション、CubeProgrammer、手動起動したOpenOCD、VCPを使うシリアル端末を閉じる。別の基板のセッションは維持する。RTT GUIの再接続中は[再接続結果とログ](atlas_bringup.md#rtt-gui)を先に確認する。

```powershell
Get-CimInstance Win32_Process |
  Where-Object Name -Match 'openocd|stlinkserver|ST-LINK_gdbserver|STM32_Programmer' |
  Select-Object ProcessId, ParentProcessId, Name, CommandLine
Get-PnpDevice -PresentOnly |
  Where-Object InstanceId -Like 'USB\VID_0483&PID_3754\*' |
  Format-List Status, FriendlyName, InstanceId
```

OpenOCDが残ったら、コマンド行のシリアル番号と起動元を照合し、自分で起動した対象だけを終了する。Windowsでは起動用のプロセスを閉じても子のOpenOCDが残ることがある。[ST-Linkサーバー](https://www.st.com/en/development-tools/st-link-server.html)は複数のクライアントで共有できるため、プロセスの存在だけで占有とは判定できない。

## 2. リセットせずに接続を確認する

[診断スクリプト](../Tool/diagnostics/stlink_recovery.ps1)は、この機体で使うSTLINK-V3（`VID_0483&PID_3754`）とSTM32G474に対応する。複合デバイスのInstanceId末尾にある24桁のシリアル番号を指定する。プローブを別の基板へ差し替えると接続先のMCUが変わるため、配線とMCUのUIDも照合する。

```powershell
$serial = Read-Host '対象ST-Linkのシリアル番号'
$tool = './Tool/diagnostics/stlink_recovery.ps1'
powershell -NoProfile -ExecutionPolicy Bypass -File $tool -Serial $serial
```

STM32CubeProgrammer CLIの `mode=HOTPLUG` でUID（`0x1FFF7590` から12バイト）を読み取る。CLIが見つからない場合は `-ProgrammerPath` に実行ファイルのフルパスを渡す。通常接続の `flash.ps1 -ConnectOnly` ではCPUがリセット・停止される場合がある。動作中の調査ではHot Plugを使う。[STの接続モードとシリアル番号の指定（UM2237）](https://www.st.com/resource/en/user_manual/dm00403500-stm32cubeprogrammer-software-description-stmicroelectronics.pdf#page=107)

| 症状 | 次に確認すること |
|---|---|
| UIDが一致し、RTTだけタイムアウトする | [RTTの再接続](#4-rttの再接続)へ進む。OpenOCDの起動ログ、ポート、実行中のFWが公開するチャネルを確認する |
| `DEV_USB_COMM_ERR`、`read version failed`、不自然なST-Link版番号や `VID:PID 0000:0000` | 対象の解放後も続く場合は手順3でUSBを復旧する |
| `STLINK-V3 not found` | シリアル番号とPIDを確認する。Windowsに対象がなければUSBを差し直す。別のPIDを指定して再起動しない |
| プローブの情報は読めるがターゲットに接続できない | ターゲットの給電、電圧基準、GND、SWDIO、SWCLKを確認する。手順2のコマンド末尾に `-Frequency 400` を追加して再試行し、実際の周波数を `SWD freq` で確認する |

FW起動後にSWD端子が使えなくなる場合は、異常時のRAM記録が失われてもよい段階で、NRST配線を確認してからCubeProgrammerの接続モード `Under Reset` を選ぶ。USB自体が応答しない段階では使わない。[STLINK-V3MINIEの端子配列](https://www.st.com/resource/en/user_manual/um2910-stlinkv3minie-debuggerprogrammer-tiny-probe-for-stm32-microcontrollers-stmicroelectronics.pdf#page=11)

## 3. 対象のUSBだけを再起動する

Windows 10 バージョン2004以降で、管理者としてPowerShellを開く。リポジトリのルートへ移動し、手順2と同じシリアル番号を入力する。VCPも一時切断される。

```powershell
$serial = Read-Host '対象ST-Linkのシリアル番号'
$tool = './Tool/diagnostics/stlink_recovery.ps1'
powershell -NoProfile -ExecutionPolicy Bypass -File $tool -Serial $serial -RestartUsb -WhatIf
```

表示されたInstanceIdが手順1の複合デバイス1台と一致することを確認してから実行する。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File $tool -Serial $serial -RestartUsb
```

[WindowsのPnPUtil](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/pnputil-command-syntax#restart-device)で `/restart-device <InstanceId>` が実行される。再認識後にUIDが読み取られる。USBの給電断は保証されない。同じPIDの機器すべてに作用する `/deviceid` やハブ全体の再起動は使わない。

再認識しない、UIDが読めない、管理者権限を使えない場合は、対象のST-LinkのUSBだけを抜き差しし、手順2を再実行する。再発時はPC直結、別のデータ通信対応ケーブル、別のUSBポート、別のプローブの順に1条件ずつ変更する。プローブを交換したらシリアル番号を選び直す。FW更新の要否は[STの更新ツールとリリースノート](https://www.st.com/en/development-tools/stsw-link007.html)で確認する。

## 4. RTTの再接続

[MainのRTT](atlas_bringup.md#mainのrtt)かRTT GUIのどちらか一方で接続する。手動の場合は `MAIN_RTT_READY` が出てから `status`、`input_status`、`temp` を照会する。GUIでは再検索して対象を選ぶ。

- `status` の `ms` が進み、`ma=0,0,0,0`、`input_status` の `src=NONE` を確認する。通信復旧だけで駆動を再開しない。
- `boot=2` は周辺基板の起動確認失敗を示す。RTTが応答していれば[起動処理とCAN接続](atlas_bringup.md)を調べる。
- Mainをリセットした場合は、駆動前に[操舵初期化キャリブレーション](atlas_bringup.md#j13で操舵を初期化キャリブレーション)を実施し、`boot=1 cal=F esc=F range=F` と温度を確認する。

## 書き込み失敗時の確認

消去・書き込み・照合の途中で接続が切れた場合は、RTTが起動しないことがある。出力を停止したまま手順2で接続先を特定し、対象の構成とELFを確認する。[通常の書き込み手順](development.md#st-link書き込み)で同じ成果物を書き込み、照合成功と再起動を確認する。接続復旧のために全消去やオプションバイト変更を行わない。
