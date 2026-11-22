# M2006の電圧余裕を用いた駆動力判定

2026-11-22、RTT手動駆動の参照加速度と荷重移動FFに、CAN2電源基板のバッテリー電圧と各輪のC610回転数を用いた駆動力判定を追加した。[定数の算出根拠](../../design/chassis_simulator_model.md#m2006の巻線と電流上限)

- `uv run --locked ./Script/test_drivers.py` が正常終了。4輪16,000 rpm、直進加速度5 m/s²の模擬入力で、24 V時は後輪FF約1.85 A、22.2 Vへの変更後は約1.19 Aになることを確認した。
- `./Script/build.ps1 -Configuration Debug` と `./Script/build.ps1 -Configuration Release` が正常終了。
- `./Script/flash.ps1 -Configuration Release -Serial 004500293033510735393935` でMainに書き込み、Verify成功。Release ELF SHA-256は `95e96b8deca9004a70f77d75a29440b13a35d34b8dae1cc4d62aaba6dd31a92e`。
- 書き込み直後は `boot=2`。全輪の電流指令が0 mAの状態でMainを再リセットすると、RTTで `boot=1 esc=F rpm=0,0,0,0 ma=0,0,0,0` を確認した。SW7は0で、操舵は未校正。

実機では書き込みと停止状態での起動結果を確認した。高回転時の電流追従と接地加速は未測定。書き込み・再リセット・RTT照会のログは `build/m2006_voltage_*` に保存した。
