"""移植前と同じファイル指定でMainのシミュレーターを起動する。"""
from chassis_sim.cli import main, run_headless  # noqa: F401


if __name__ == "__main__":
    raise SystemExit(main())
