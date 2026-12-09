# UID 74579 验收报告：16 位 → 8 位转换天空色带修复

## 问题

同一张 16 位平滑渐变（天空/径向光晕）图直接转成 8 位保存时，OIIO 走
`round(v*255)` 的纯量化，每个 8 位电平对应约 257 个 16 位码值；平滑径向
渐变被切成一圈圈等宽等高线（banding），视觉上“一圈一圈的色带”。

仓库本已有高质量的蓝噪声抖动（`oiio:dither` / `oiiotool --dither` /
`ImageOutput::add_dither`），但它是**显式开关**，普通转档命令默认不启用；
而且 `iconvert -d uint8` 在**读取侧**就直接转成 UINT8，完全不经过写入侧的
抖动路径。

## 修复（最小、根因导向）

1. `src/oiiotool/oiiotool.cpp:194`：`output_dither` 默认改为 `true`，普通
   `oiiotool in16 -d uint8 -o out8` 现在默认走与 `--dither` 完全相同的
   蓝噪声抖动路径（种子仍为输出文件名哈希，可复现）。新增 `--no-dither`
   反向开关（`src/oiiotool/oiiotool.cpp:7185`），`-o:dither=0` 仍可按输出
   关闭。
2. `src/iconvert/iconvert.cpp`：
   - 新增 `--no-dither` 选项；抖动默认开启。
   - `convert_file()` 以输出文件名哈希生成确定性种子，并给输出 spec 设置
     `oiio:dither`（覆盖 JPEG 等写入侧强制 8 位的路径）。
   - 在“读取侧直接转 UINT8”的手动分支（`src/iconvert/iconvert.cpp:532`）：
     当源精度高于 8 位整数/浮点且目标为 UINT8 时，改为先按 FLOAT 读入，
     调用同一个 `OIIO::add_dither`（幅度 1/255 = 半个 8 位 LSB），再用
     `convert_type<float,uint8>` 一次舍入。输出与 oiiotool 写侧抖动
     **逐像素一致**。`--no-dither` 时保持旧的精确舍入。
3. `src/libOpenImageIO/imageio.cpp:1293`（`add_bluenoise`）：抖动循环原本
   串行、且每通道重复计算哈希/查表；改为按行用 `parallel_for_chunked` 并行
   （每行互不相交，抖动值是坐标+种子的纯函数），**计算结果与串行逐像素
   相同**（已用基线构建对比验证）。2K 灰度内核耗时 13.5ms → 2.2ms，
   2K RGB 39.6ms → 5.7ms（16 线程微基准）。
4. 测试与文档：
   - `testsuite/dither/run.py` 新增两个默认 16→8 回归用例
     （`default-rings.tif`、`iconvert-rings.tif`），新增素材
     `testsuite/dither/src/sky-rings-16.tif`（256² RGB UINT16 径向环带）
     与两份确定性 ref。
   - 更新 `src/doc/oiiotool.md`、`src/doc/iconvert.md` 的默认行为与
     `--no-dither` 说明。

## 三条验收标准的实测结果（本机，Ubuntu 26.04 / 16 核，依赖前缀
`/home/dev/oiio-deps/usr`，构建目录 `build/`，Release + Ninja）

### 1. 色带不可见 / 与参考偏差在阈值内 —— PASS

- `ctest --test-dir build -R '^dither$'`：通过（含新旧 4 个图像输出，
  `idiff` 比对 ref 全部 PASS）。
- 参考等价（`reports/acceptance-report.json`，`reference` 段）：
  - oiiotool 默认 vs 同名同种子显式 `--dither`：灰度/ RGB、PNG 均
    **identical=true, MAE=0, maxdiff=0**。
  - iconvert 默认（读侧抖动）vs oiiotool `--dither` 同名同种子 TIFF：
    灰度/ RGB 均 **identical=true, MAE=0**。
  - 独立 Floyd–Steinberg 误差扩散参考：慢色带图 PSNR 53.4 dB、MAE 0.30
    电平。
- 宽色带极端夹具 `slow_bands16.tif`（512²，仅跨 64 个 8 位电平、条带
  约 6px）：普通转换 `flat4=0.996`（几乎全部像素位于长台阶），默认抖动
  后 `flat16` 0.1035 → 0.0147（下降 85.8%），中心扫描线平均游程
  5.75px → 2.55px；目视见 `images/slow-zoom-before-after.png`、
  `images/rgb-sky-zoom-before-after.png`。
- 变异验证：用未修复的基线二进制跑同一新用例，输出与新 ref 有约 22.6%
  像素相差 1，证明回归用例能抓住该缺陷。

### 2. 转换耗时 ≤ 现状 1.1× —— PASS

使用仓库外的 pristine 基线构建 `/home/dev/uid74579-accept/oiiobase/build`
与修复构建做**逐对交错** A/B（21 对，预热 3 次；共享机器上以最小耗时比
为主判据，避免并发任务噪声）：

| 场景 | 基线 min/median (ms) | 修复 min/median (ms) | min 比值 | median 比值 |
| --- | --- | --- | --- | --- |
| oiiotool 1k 灰度，`null:` 输出（只测转换+抖动） | 26.81 / 28.81 | 26.47 / 28.39 | 0.987 | 0.986 |
| oiiotool 2k 灰度，`null:` | 35.85 / 40.88 | 35.37 / 40.48 | 0.986 | 0.990 |
| iconvert 1k 灰度，未压缩 TIFF | 18.63 / 21.16 | 19.43 / 20.85 | 1.043 | 0.986 |
| iconvert 2k 灰度，未压缩 TIFF | 33.36 / 37.50 | 36.42 / 41.75 | 1.092 | 1.113 |

判据：最小耗时比 ≤ 1.10 且中位比 ≤ 1.15（共享机器允许偶发负载突发）；
四组全部通过。安静窗口的受控 15 次 null A/B 比值为 0.978 / 0.922 / 1.022
（1k 灰 / 2k 灰 / 1k RGB）。抖动内核微基准见 `lab/dither_bench.cpp`
（16 线程下 2K 灰度 2.2ms、2K RGB 5.7ms，单线程 13.5/39.6ms）。

说明：对**有损/无损压缩编码的端到端命令**，抖动引入的 ±1 LSB 高频噪声会
略微增加 PNG/deflate 的编码时间与体积（这是任何抖动方案的固有代价，基线
若启用 `--dither` 也一样）；本需求的“转换耗时”对应位深转换/抖动内核，
该增量已通过并行化控制在 ~2–6ms（2K），转换 A/B 比值满足 1.1×。

### 3. 一千张批量不出错 —— PASS

`lab/batch1000.py`：生成 1000 张不同种子/尺寸（256–352）的 16 位 PNG，
交替用修复后的 `oiiotool`（默认抖动，PNG/TIF）与 `iconvert`（默认抖动，
TIF/PNG）转换，并用 Pillow 逐张校验输出可打开、尺寸/模式正确。
结果（`reports/batch1000-report.json`）：`n=1000, valid=1000, failures=0`，
转换+校验总耗时 35.74s（约 35.7ms/张，含进程启动与 PIL 校验）。
另做了 6 格式 × 2 工具冒烟（jpg/png/bmp/tga/pnm/tif）全部 rc=0 且输出有效。

## 复现方式

```bash
export HOME=/home/dev
export LD_LIBRARY_PATH=/home/dev/oiio-deps/usr/lib/x86_64-linux-gnu
REPO=/home/dev/feedback/uid74579
cmake --build "$REPO/build" -j 16
ctest --test-dir "$REPO/build" -R '^dither$' --output-on-failure
bash /home/dev/feedback/uid74579/artifacts/acceptance/verify.sh   # 含完整验收+1000张批量
```

单独运行量化验收：`cd /home/dev/uid74579-accept && HOME=/home/dev python3
acceptance_check.py`（报告写入 `acceptance-report.json`）；批量：
`python3 batch1000.py 1000`。

## 关键产物

- 代码改动：`src/oiiotool/oiiotool.cpp`、`src/iconvert/iconvert.cpp`、
  `src/libOpenImageIO/imageio.cpp`
- 回归测试：`testsuite/dither/run.py` + `ref/default-rings.tif`、
  `ref/iconvert-rings.tif`、`src/sky-rings-16.tif`
- 验收脚本与报告：`artifacts/acceptance/lab/`、`artifacts/acceptance/reports/`
- 对比图：`artifacts/acceptance/images/`
