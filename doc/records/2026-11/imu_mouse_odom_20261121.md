# IMU起動時キャリブレーションとマウスオドメトリ

2026-11-21。4WS Mainの `123600b` に対する差分を検証した。対象はMainのICM-20602と、電源基板からのCAN2 `0x241`。STM32G474向けビルドとHALモックで確認した。

- `./Script/build.ps1 -Configuration Debug` と `./Script/build.ps1 -Configuration Release` が成功。Debug ELFのSHA256は `7b0fdd7b30b7727bb7de978e63162b255b4c629fe9c94ecb88fccf9a74e3c4b5`、Releaseは `158d65d74884c1c50232386bf82d458f1e094ddb1f269435b71aa618e6604f03`。
- `python ./Script/test_drivers.py` が成功。IMUは新規データだけを数え、変動・範囲超過・取得中断で蓄積をやり直し、1,000サンプルでバイアスを適用すること、SPI異常でキャリブレーションを無効にすることを確認した。
- マウスはCAN2のDLC 6と8を積算し、CAN1とDLC 7を積算から除外することを確認した。同じデルタの連続受信と再読取りを区別し、200 msの受信期限切れで累積変位を保持することを確認した。CAN受信からUART4の `MOUSE` 表示まで通し、`ODOM` と `MOUSE` の1行表示がCRLF込みで200 byte以下であることを確認した。
- 実機書込み・走行は未実施。静止キャリブレーションの完了と、ADNS-3080の実効分解能・軸方向・既知距離での変位は実機確認が残る。
