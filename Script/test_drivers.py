"""実ドライバをHALモックと組み合わせてホスト上で検証する。実機には接続しない。"""
import argparse
from pathlib import Path
import shutil
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', help='ホスト用clang/gccの実行ファイル。省略時はclangを検索')
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
compiler = args.cc or shutil.which('clang')
if not compiler:
    candidate = Path('C:/Program Files/LLVM/bin/clang.exe')
    if candidate.exists():
        compiler = str(candidate)
if not compiler:
    parser.error('ホスト用コンパイラーが見つかりません。--ccで指定してください。')
out = root / 'build' / 'host-tests'
out.mkdir(parents=True, exist_ok=True)
sources = [
    'Application/App/app_motor_debug.c', 'Application/Protocol/atlas_motor_packet.c',
    'Application/App/app_board_reset.c',
    'Application/App/app_host_rtt.c', 'Application/App/app_steer_update.c',
    'Application/App/app_update_buffer.c',
    'Application/App/app_power_features.c', 'Application/App/app_power_update.c',
    'Tests/test_peripherals.c', 'Application/App/app_monitor.c', 'Application/App/app_yaw.c',
    'Application/App/app_oled_pages.c', 'Application/App/app_oled_rx.c', 'Application/App/app_upper_input.c',
    'Application/App/app_sub_update.c', 'Application/App/app_cm4_uart.c', 'Application/Board/board_cm4_uart.c', 'Application/Protocol/cm4_uart_packet.c',
    'Application/Board/board_imu_spi.c', 'Application/Board/board_oled_i2c.c',
    'Application/Device/imu.c', 'Application/Device/oled.c',
    'Application/Device/orion_can.c', 'Application/Protocol/orion_telemetry.c',
    'Tests/test_drivers.c', 'Application/Board/board_can.c',
    'Application/Board/board_debug_uart.c', 'Application/Board/board_user_adc.c',
    'Application/Board/board_pwm_math.c', 'Application/Board/board_buzzer.c',
    'Application/Board/board_time.c', 'Application/Device/buzzer.c',
    'Application/Device/user_switch.c', 'Application/Device/user_switch_board.c',
    'Application/Protocol/power_packet.c', 'Application/Device/power_board.c',
    'Application/Board/board_control_timer.c', 'Application/App/app_control.c', 'Application/App/app.c', 'Application/App/app_led.c', 'Application/App/app_buzzer.c', 'Application/App/app_diagnostics.c',
    'Application/App/app_debug_uart.c',
]
exe = out / 'test_drivers.exe'
subprocess.run([compiler, '-std=c11', '-Wall', '-Wextra', '-Werror',
    '-I', str(root / 'Tests/mocks'), '-I', str(root / 'Application'),
    *[str(root / source) for source in sources], '-o', str(exe)], check=True, cwd=out)
subprocess.run([str(exe)], check=True, cwd=out)
subprocess.run([str(exe), 'pad-ball'], check=True, cwd=out)
subprocess.run([str(exe), 'pad-ball', 'chip'], check=True, cwd=out)
subprocess.run([str(exe), 'alarm'], check=True, cwd=out)
subprocess.run([str(exe), 'led'], check=True, cwd=out)
subprocess.run([str(exe), 'app'], check=True, cwd=out)
subprocess.run([str(exe), 'peripherals'], check=True, cwd=out)
subprocess.run([str(exe), 'motor'], check=True, cwd=out)
for case in ('boot', 'boot-reply', 'boot-fault', 'boot-arbitration'):
    subprocess.run([str(exe), case], check=True, cwd=out)
subprocess.run([str(exe), 'update'], check=True, cwd=out)
subprocess.run([str(exe), 'power'], check=True, cwd=out)
subprocess.run([str(exe), 'power-bench'], check=True, cwd=out)
subprocess.run([str(exe), 'oled-groups'], check=True, cwd=out)
subprocess.run([str(exe), 'upper-oled'], check=True, cwd=out)
for case in ('link-diag', 'diagnostics', 'heat', 'hot-drive', 'disconnect', 'overcurrent',
             'link-restart', 'link-fault', 'link-missing', 'link-charge'):
    subprocess.run([str(exe), case], check=True, cwd=out)
subprocess.run([str(exe), 'cm4-uart'], check=True, cwd=out)
subprocess.run([str(exe), 'rtt-buttons'], check=True, cwd=out)
subprocess.run([str(exe), 'gyro-hold'], check=True, cwd=out)
subprocess.run([str(exe), 'rtt-manual'], check=True, cwd=out)
subprocess.run([str(exe), 'rtt-manual-voltage'], check=True, cwd=out)
subprocess.run([str(exe), 'rtt-manual-braking'], check=True, cwd=out)
subprocess.run([str(exe), 'rtt-manual-slow'], check=True, cwd=out)
for mode in ('3', '5'):
    subprocess.run([str(exe), 'field-yaw', mode], check=True, cwd=out)
    subprocess.run([str(exe), 'field-yaw', mode, 'change'], check=True, cwd=out)
for mode in range(3):
    subprocess.run([str(exe), 'uart-polar', str(mode)], check=True, cwd=out)
    subprocess.run([str(exe), 'uart-polar', str(mode), 'agile'], check=True, cwd=out)
subprocess.run([str(exe), 'idle-angle'], check=True, cwd=out)
# 実舵を模擬し、発進・直角変更・左右の円弧・反転・停止で4輪の目標を照合する。
def replay(mode, agility, commands):
    result = subprocess.run([str(exe), 'arc-replay', str(mode), str(agility)], check=True,
                            cwd=out, text=True, input='\n'.join(commands)+'\n', stdout=subprocess.PIPE)
    rows = [list(map(float, line.split())) for line in result.stdout.splitlines()]
    assert len(rows) == len(commands)
    return rows


for sign in (-1, 1):
    commands = ['3000 0 0']*25 + [f'3000 {sign*1571} {-sign*1571}']*40
    commands += [f'3000 {sign*i*50} {-sign*i*50}' for i in range(120)]
    commands += ['3000 3000 142']*40 + ['0 0 0']*40
    baseline = replay(3, 255, commands)
    full = replay(5, 255, commands)
    near = replay(5, 254, commands)
    # 実舵が直交する発進で、加速保留から直接積分までを確認する。
    launch = [f'3000 {sign*1571} {-sign*1571}']*5
    speeds = [replay(5, g, launch)[0][1] for g in (153, 204, 255)]
    assert speeds[0] < 0.001 and 0.045 < speeds[1] < 0.055 and speeds[2] > 0.099, speeds
    for index, (ref, actual, partial) in enumerate(zip(baseline, full, near)):
        # vx, vyと全輪の角度・rpm。力配分のFF許可率は比較しない。
        assert ref[5:] == actual[5:], (index, ref, actual)
        assert max(abs(ref[i]-partial[i]) for i in (5, 6)) < 0.005, (index, ref, partial)
    print('PASS: A1 full response', sign)
for sign in (-1, 1):
    subprocess.run([str(exe), 'arc', str(sign)], check=True, cwd=out)
for agility in (0, 102, 255):
    subprocess.run([str(exe), 'corner', str(agility)], check=True, cwd=out)
    subprocess.run([str(exe), 'corner', str(agility), 'turning'], check=True, cwd=out)
for scenario in ('agile', 'efficient', 'same', 'large', 'preposition', 'unwind', 'correction', 'reverse'):
    subprocess.run([str(exe), 'allocation', scenario], check=True, cwd=out)
subprocess.run([str(exe), 'uart-cal'], check=True, cwd=out)
subprocess.run([str(exe), 'rtt-upper-cal'], check=True, cwd=out)
subprocess.run([str(exe), 'power-fw'], check=True, cwd=out)
