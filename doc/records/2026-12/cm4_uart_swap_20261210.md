# 2026-12-10 J13のTX/RXスワップ検証

- 4WS Main（STM32G474）とRadxa ZEROを接続。変更前のMain Flashは手元のReleaseバイナリーと一致し、J13向けfeedbackの送信登録数は増加した。ZEROの受信は26秒間で0バイトだった。
- 4WS_MainFWのベースは `48241b7`。LPUART1のTX/RXスワップを有効にした状態で、Debug／Releaseビルドと `python ./Script/test_drivers.py` が成功した。Release ELFのSHA256は `9133D39C94B945584642F773B740F912A79AB5B6FB76E9223E34F19CF7F400C8`。
- MainのST-Linkで手動駆動とモーターデバッグが無効なことを読み取った。ZEROの制御サービスを停止した状態でReleaseの書き込みを試みたが、STM32CubeProgrammerが内部Flashの消去段階でエラーを返した。その後は同じST-Linkのデバッグインターフェースで `DEV_USB_COMM_ERR` が発生し、OpenOCDでもプローブのバージョン読み取りに失敗した。MainのUART4診断出力は継続していた。
- 変更後のFWでの書き込み照合とJ13の送受信は未確認。ZEROから機体への指令送信は行っていない。

## ST-Link復帰後の確認

- VS Code終了後もSWDが応答しなかったため、管理者権限の `pnputil /restart-device` でST-LinkのUSB複合デバイスだけを再起動した。WindowsのUSBハブポート単体の再起動も試行した。SWDは復帰しても不安定だった。
- アプリ領域86,016バイトの消去状態を確認し、OpenOCDで再消去を伴わずReleaseを書き込んだ。Flashの読み戻し85,892バイトはReleaseのBINと全バイト一致した。SHA256は `98B23FC498EEF225AAF050C8C9B5F5E5F58A795AF37E47B942BCC862D3BD8A11`。起動後にLPUART1の `CR2.SWAP=1` とMainのfeedback送信登録カウンタの増加を確認した。
- PC→ZEROのUDPユニキャストとZERO→PCのマルチキャストを確認した。別途、PCから停止フラグ付きmode 3のカウンタ73を送り、ZEROの指令ブリッジのUART送信処理まで確認した。Mainによるカウンタ73の受理とZEROでのfeedback受信は未確認。通常の制御サービスは停止状態。

## STM32側の送受信レジスタ確認

- SWDのHot PlugでLPUART1を読み取り、`CR1=0x0000000D`、`CR2=0x00008000`、`CR3=0x00000041`、`BRR=0x0000AA00`を確認した。スワップ、送受信イネーブル、受信DMAは設定済み。観測時の`ISR=0x006200D0`では送信完了と送受信許可応答が立ち、パリティ・フレーミング・ノイズ・オーバーランのフラグは立っていなかった。
- DMA1 Ch3はLPUART1のRDRを512バイトの循環バッファへ、Ch4は128バイトの送信バッファをLPUART1のTDRへ転送する設定。DMAMUXの要求はRX=34、TX=35だった。送信バッファ先頭は`AB EA`、送信DMA残数は転送中に89、Mainの送信連番は継続して変化した。
- PCから停止フラグ付きmode 3（カウンタ137）を送信。ZEROのトレースで65バイトUDPの受理とUARTへの72バイト書込みを確認した。送信後のMainでは受信DMA残数512、受信消費数・DMA境界数・返信カウンタはいずれも0だった。ZERO側の受信も0バイト。J13では両方向とも物理信号を未確認で、走行指令は送っていない。

## UARTボーレート設定の照合

- STM32の実機で `RCC_CFGR=0x0000000F`、`RCC_PLLCFGR=0x11005532`、`RCC_CCIPR=0x22000000` を読んだ。LPUART1は170 MHzのPCLK1、`PRESC=0`（1分周）、`BRR=0xAA00`（43,520）で、公称は `170 MHz × 256 / 43,520 = 1 Mbps`。動作中のHAL tickはOpenOCDの5,000 ms待機の前後で5,005増えた。
- ZEROの稼働中のUART_AO_Bからボー設定レジスタ `0x01800007` を読んだ。24 MHz発振器を3分周し、ボー分周器は8なので公称1 Mbps。受信専用で115,200～2,000,000 baudの10設定を試し、すべて0バイトだった。終了後は1 Mbps・8N1に戻した。端子波形の周期は未照合。

## STM32のボーレート切替とZEROの端子確認

- OpenOCDで起動時のLPUART1設定をRAM上だけで変更した。9600 baudはPCLK1を8分周して `BRR=0x8A58B`、115200 baudは1分周で `BRR=0x5C3B2` を実機から読み取った。ZEROもそれぞれ同じボーレートで開き、停止フラグ付きmode 3を送った。両方ともZEROは受信0バイトだった。STM32を再起動して `BRR=0xAA00` に戻ったことを確認し、ZEROも1 Mbps・8N1に戻した。
- ZEROのAOバンクの入力値を、ピンの多重化設定を変えずに採取した。9600 baud設定でGPIOAO_2（TX）に約105 µs間隔のエッジを確認した。1 Mbps設定ではTXの36,290エッジを検出し、短い間隔の最頻値は1,000 nsだった。GPIOAO_3（RX）は各設定の観測区間でLowのままで、遷移はなかった。
- Radxa OSのUART_AO_Bオーバーレイは現行のデバイスツリーとピン割り当てで有効。代替のUART_EE_CオーバーレイをベースDTBに合成し、別のUARTが有効になることをオフラインで確認した。代替ポートの有効化と実配線は未実施。
